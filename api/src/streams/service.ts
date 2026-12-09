import type { FastifyBaseLogger } from 'fastify';
import {
  StreamConfigSchema,
  srtPort,
  type LogEntry,
  type OutputView,
  type ServerMessage,
  type StreamConfig,
  type StreamState,
  type StreamStats,
  type StreamStatus,
  type StreamView,
} from '@openstreamer/shared';
import type { StreamRow, UserRow } from '../db/schema.ts';
import { conflict, notFound, unavailable } from '../errors.ts';
import type { GatewayHandlers, NodeGateway, NodeInfo } from '../nodes/gateway.ts';
import type {
  NodeStreamStatus,
  ProtoLogLevel,
  ProtoStreamConfig,
  ProtoStreamState,
  ProtoStreamStats,
} from '../nodes/protocol.ts';
import { newId, type SecretBox } from '../security/crypto.ts';
import type { StreamRepository, StreamSystemQueries, StreamWithOwner } from './repository.ts';
import { isActive, type RuntimeStore } from './runtime.ts';

/** Delivers a message to the WebSocket connections of one user. */
export interface EventPublisher {
  publish(ownerId: string, message: ServerMessage): void;
}

export interface StreamServiceDeps {
  repo: StreamRepository;
  system: StreamSystemQueries;
  runtime: RuntimeStore;
  gateway: NodeGateway;
  secrets: SecretBox;
  events: EventPublisher;
  logger: FastifyBaseLogger;
}

const STATE_MAP: Record<ProtoStreamState, StreamState> = {
  STREAM_STATE_UNSPECIFIED: 'starting',
  STREAM_STATE_STARTING: 'starting',
  STREAM_STATE_WAITING_PEER: 'waiting_peer',
  STREAM_STATE_STREAMING: 'streaming',
  STREAM_STATE_STOPPING: 'stopping',
  STREAM_STATE_STOPPED: 'stopped',
  STREAM_STATE_FAILED: 'failed',
  STREAM_STATE_RESTARTING: 'restarting',
};

const LEVEL_MAP: Record<ProtoLogLevel, LogEntry['level']> = {
  LOG_LEVEL_UNSPECIFIED: 'info',
  LOG_LEVEL_DEBUG: 'debug',
  LOG_LEVEL_INFO: 'info',
  LOG_LEVEL_WARNING: 'warning',
  LOG_LEVEL_ERROR: 'error',
};

/** The stored config never contains the passphrase (it lives encrypted in passphrase_enc). */
type StoredConfig = StreamConfig;

export class StreamService implements GatewayHandlers {
  readonly #d: StreamServiceDeps;
  readonly #log: FastifyBaseLogger;
  readonly #ownerCache = new Map<string, string>(); // stream id -> owner id
  #startQueue: Promise<unknown> = Promise.resolve(); // serialises scheduling decisions

  constructor(deps: StreamServiceDeps) {
    this.#d = deps;
    this.#log = deps.logger.child({ component: 'streams' });
  }

  // -------------------------------------------------------------------------------------------
  // User operations (always scoped to the calling user)
  // -------------------------------------------------------------------------------------------

  async list(user: UserRow): Promise<StreamView[]> {
    return (await this.#d.repo.list(user.id)).map((r) => this.#toView(r));
  }

  async get(user: UserRow, id: string): Promise<StreamView> {
    return this.#toView(await this.#own(user, id));
  }

  async owns(userId: string, id: string): Promise<boolean> {
    return (await this.#d.repo.get(userId, id)) !== undefined;
  }

  async create(user: UserRow, body: unknown): Promise<StreamView> {
    const config = StreamConfigSchema.parse(body);
    if ((await this.#d.repo.count(user.id)) >= user.max_streams) {
      throw conflict(`stream limit reached (${user.max_streams})`);
    }
    const { stored, passphrase } = this.#split(config);
    const now = Date.now();
    const row: StreamRow = {
      id: newId(),
      owner_id: user.id,
      name: config.name,
      config_json: JSON.stringify(stored),
      passphrase_enc: passphrase ? this.#d.secrets.encrypt(passphrase) : null,
      desired_state: 'stopped',
      node_id: null,
      last_error: null,
      created_at: now,
      updated_at: now,
    };
    await this.#d.repo.insert(row);
    this.#ownerCache.set(row.id, user.id);
    this.#log.info({ streamId: row.id, userId: user.id }, 'stream created');
    return this.#toView(row);
  }

  async update(user: UserRow, id: string, body: unknown): Promise<StreamView> {
    const row = await this.#own(user, id);
    if (row.desired_state === 'running') throw conflict('stop the stream before changing its configuration');
    const config = StreamConfigSchema.parse(body);
    const { stored, passphrase } = this.#split(config);

    let passphraseEnc: string | null;
    if (config.output.protocol !== 'srt' || passphrase === null) passphraseEnc = null;
    else if (passphrase === undefined) passphraseEnc = row.passphrase_enc; // unchanged
    else passphraseEnc = this.#d.secrets.encrypt(passphrase);

    await this.#d.repo.update(user.id, id, {
      name: config.name,
      config_json: JSON.stringify(stored),
      passphrase_enc: passphraseEnc,
      last_error: null,
    });
    return this.get(user, id);
  }

  async remove(user: UserRow, id: string): Promise<void> {
    const row = await this.#own(user, id);
    if (row.desired_state === 'running') throw conflict('stop the stream before deleting it');
    await this.#d.repo.delete(user.id, id);
    this.#d.runtime.delete(id);
    this.#ownerCache.delete(id);
    this.#log.info({ streamId: id, userId: user.id }, 'stream deleted');
  }

  start(user: UserRow, id: string): Promise<StreamView> {
    // Scheduling (node choice, listener port allocation) must not interleave.
    const run = this.#startQueue.then(() => this.#start(user, id));
    this.#startQueue = run.catch(() => undefined);
    return run;
  }

  async #start(user: UserRow, id: string): Promise<StreamView> {
    const row = await this.#own(user, id);
    const rt = this.#d.runtime.get(id);
    if (row.desired_state === 'running' && this.#d.gateway.isOnline(row.node_id) && rt && isActive(rt.state)) {
      return this.#toView(row); // already running: idempotent
    }
    const config = this.#config(row);
    const node = await this.#pickNode(row.id, config);

    await this.#d.repo.update(user.id, id, { desired_state: 'running', node_id: node.nodeId, last_error: null });
    const updated = (await this.#d.repo.get(user.id, id))!;
    this.#d.runtime.set(id, {
      state: 'starting',
      message: `scheduled on node ${node.nodeId}`,
      restarts: 0,
      nodeId: node.nodeId,
      stats: null,
    });
    const proto = this.#toProto({ ...updated, media_dir: user.media_dir });
    this.#d.gateway.send(node.nodeId, { start: { config: proto } });
    this.#log.info({ streamId: id, userId: user.id, nodeId: node.nodeId }, 'stream start requested');
    this.#publishStatus(user.id, updated);
    return this.#toView(updated);
  }

  async stop(user: UserRow, id: string): Promise<StreamView> {
    const row = await this.#own(user, id);
    await this.#d.repo.update(user.id, id, { desired_state: 'stopped' });
    const nodeId = row.node_id;
    if (nodeId && this.#d.gateway.send(nodeId, { stop: { streamId: id, reason: 'stopped by user' } })) {
      const rt = this.#d.runtime.get(id);
      if (rt && isActive(rt.state)) {
        this.#d.runtime.set(id, { ...rt, state: 'stopping', message: 'stop requested' });
      }
    } else {
      this.#d.runtime.set(id, { state: 'stopped', message: 'stopped', restarts: 0, nodeId, stats: null });
    }
    this.#log.info({ streamId: id, userId: user.id }, 'stream stop requested');
    const updated = (await this.#d.repo.get(user.id, id))!;
    this.#publishStatus(user.id, updated);
    return this.#toView(updated);
  }

  async logs(user: UserRow, id: string): Promise<LogEntry[]> {
    await this.#own(user, id);
    return this.#d.runtime.logs(id);
  }

  /** Admin action: stop everything a (disabled) user is running. */
  async stopAllForOwner(ownerId: string): Promise<void> {
    for (const row of await this.#d.system.runningForOwner(ownerId)) {
      await this.#d.system.setDesired(row.id, 'stopped', null);
      if (row.node_id) this.#d.gateway.send(row.node_id, { stop: { streamId: row.id, reason: 'user disabled' } });
    }
  }

  // -------------------------------------------------------------------------------------------
  // Node gateway events
  // -------------------------------------------------------------------------------------------

  async onNodeOnline(nodeId: string, running: NodeStreamStatus[]): Promise<ProtoStreamConfig[]> {
    for (const st of running) await this.#applyStatus(nodeId, st);
    const desired = await this.#d.system.desiredOnNode(nodeId);
    for (const row of desired) {
      const rt = this.#d.runtime.get(row.id);
      if (!rt || rt.state === 'node_offline' || rt.nodeId !== nodeId) {
        this.#d.runtime.set(row.id, { state: 'starting', message: 'node is back online', restarts: rt?.restarts ?? 0, nodeId, stats: null });
        this.#publishStatus(row.owner_id, row);
      }
    }
    return desired.map((row) => this.#toProto(row));
  }

  onNodeOffline(nodeId: string): void {
    for (const [id, rt] of this.#d.runtime.entries()) {
      if (rt.nodeId !== nodeId) continue;
      void this.#d.system.getWithOwner(id).then((row) => {
        if (!row) return;
        if (row.desired_state === 'running') {
          this.#d.runtime.set(id, { ...rt, state: 'node_offline', message: `worker node ${nodeId} is offline`, stats: null });
        } else {
          this.#d.runtime.set(id, { ...rt, state: 'stopped', message: 'stopped', stats: null });
        }
        this.#publishStatus(row.owner_id, row);
      });
    }
  }

  onStatus(nodeId: string, status: NodeStreamStatus): void {
    this.#applyStatus(nodeId, status).catch((err) => this.#log.error({ err }, 'status handling failed'));
  }

  onStats(nodeId: string, streamId: string, s: ProtoStreamStats): void {
    const rt = this.#d.runtime.get(streamId);
    if (!rt || rt.nodeId !== nodeId) return;
    const stats: StreamStats = {
      packetsOut: s.packetsOut,
      bytesOut: s.bytesOut,
      bitrateKbps: Math.round(s.bitrateKbps * 10) / 10,
      videoFps: Math.round(s.videoFps * 10) / 10,
      mediaTimeMs: s.mediaTimeMs,
      uptimeMs: s.uptimeMs,
      reconnects: s.reconnects,
    };
    this.#d.runtime.setStats(streamId, stats);
    void this.#ownerOf(streamId).then((owner) => {
      if (owner) this.#d.events.publish(owner, { type: 'stats', streamId, stats });
    });
  }

  onLog(nodeId: string, streamId: string, level: ProtoLogLevel, message: string, unixMs: number): void {
    const rt = this.#d.runtime.get(streamId);
    if (!rt || rt.nodeId !== nodeId) return;
    const entry: LogEntry = {
      time: new Date(unixMs || Date.now()).toISOString(),
      level: LEVEL_MAP[level] ?? 'info',
      message: message.slice(0, 2000),
    };
    this.#d.runtime.appendLog(streamId, entry);
    void this.#ownerOf(streamId).then((owner) => {
      if (owner) this.#d.events.publish(owner, { type: 'log', streamId, entry });
    });
  }

  async #applyStatus(nodeId: string, st: NodeStreamStatus): Promise<void> {
    const row = await this.#d.system.getWithOwner(st.streamId);
    const state = STATE_MAP[st.state] ?? 'starting';
    if (!row) {
      // Deleted while running somewhere: make sure it stops.
      if (isActive(state)) this.#d.gateway.send(nodeId, { stop: { streamId: st.streamId, reason: 'stream no longer exists' } });
      return;
    }
    if (row.node_id !== nodeId && isActive(state)) {
      // Running on a node it is not assigned to (e.g. rescheduled while that node was offline).
      this.#d.gateway.send(nodeId, { stop: { streamId: st.streamId, reason: 'stream assigned to another node' } });
      return;
    }
    this.#d.runtime.set(row.id, { state, message: st.message, restarts: st.restarts, nodeId });
    if (row.desired_state === 'running' && (state === 'stopped' || state === 'failed')) {
      // The node gave up (crash loop, bad config) or the input ended: reflect that as stopped.
      await this.#d.system.setDesired(row.id, 'stopped', state === 'failed' ? st.message : null);
      row.desired_state = 'stopped';
      row.last_error = state === 'failed' ? st.message : null;
    }
    this.#publishStatus(row.owner_id, row);
  }

  // -------------------------------------------------------------------------------------------
  // Helpers
  // -------------------------------------------------------------------------------------------

  async #own(user: UserRow, id: string): Promise<StreamRow> {
    const row = await this.#d.repo.get(user.id, id);
    if (!row) throw notFound('stream not found'); // also for other users' streams
    return row;
  }

  async #ownerOf(streamId: string): Promise<string | undefined> {
    let owner = this.#ownerCache.get(streamId);
    if (!owner) {
      owner = (await this.#d.system.getWithOwner(streamId))?.owner_id;
      if (owner) this.#ownerCache.set(streamId, owner);
    }
    return owner;
  }

  #split(config: StreamConfig): { stored: StoredConfig; passphrase: string | null | undefined } {
    if (config.output.protocol !== 'srt') return { stored: config, passphrase: null };
    const { passphrase, ...srt } = config.output.srt;
    return { stored: { ...config, output: { ...config.output, srt } }, passphrase };
  }

  #config(row: StreamRow): StoredConfig {
    return JSON.parse(row.config_json) as StoredConfig;
  }

  async #pickNode(streamId: string, config: StoredConfig): Promise<NodeInfo> {
    const nodes = this.#d.gateway.onlineNodes();
    if (nodes.length === 0) throw unavailable('no worker node is online');

    const port =
      config.output.protocol === 'srt' && config.output.srt.mode === 'listener' ? srtPort(config.output.url) : null;

    const candidates: { node: NodeInfo; load: number }[] = [];
    let portProblem: string | null = null;
    for (const node of nodes) {
      const assigned = await this.#d.system.desiredOnNode(node.nodeId);
      const others = assigned.filter((r) => r.id !== streamId);
      if (others.length >= node.maxStreams) continue;
      if (port !== null) {
        if (port < node.listenPortMin || port > node.listenPortMax) {
          portProblem = `SRT listener port must be between ${node.listenPortMin} and ${node.listenPortMax}`;
          continue;
        }
        const taken = others.some((r) => {
          const c = this.#config(r);
          return c.output.protocol === 'srt' && c.output.srt.mode === 'listener' && srtPort(c.output.url) === port;
        });
        if (taken) {
          // Do not reveal whose stream holds the port.
          portProblem = `port ${port} is already in use; choose another listener port`;
          continue;
        }
      }
      candidates.push({ node, load: others.length });
    }
    if (candidates.length === 0) {
      if (portProblem) throw conflict(portProblem);
      throw unavailable('all worker nodes are at capacity');
    }
    candidates.sort((a, b) => a.load - b.load || a.node.cpuPercent - b.node.cpuPercent);
    return candidates[0]!.node;
  }

  #toProto(row: StreamWithOwner): ProtoStreamConfig {
    const c = this.#config(row);
    const input: ProtoStreamConfig['input'] =
      c.input.kind === 'file'
        ? { kind: 'KIND_FILE', path: c.input.path, mediaScope: row.media_dir, url: '', realtime: c.input.realtime, loop: c.input.loop }
        : { kind: 'KIND_URL', path: '', mediaScope: '', url: c.input.url, realtime: false, loop: false };

    let output: ProtoStreamConfig['output'];
    if (c.output.protocol === 'srt') {
      const s = c.output.srt;
      output = {
        protocol: 'PROTOCOL_SRT',
        url: c.output.url,
        srt: {
          mode: s.mode === 'listener' ? 'MODE_LISTENER' : s.mode === 'rendezvous' ? 'MODE_RENDEZVOUS' : 'MODE_CALLER',
          passphrase: row.passphrase_enc ? this.#d.secrets.decrypt(row.passphrase_enc) : '',
          pbkeylen: s.pbkeylen,
          streamid: s.streamId,
          latencyMs: s.latencyMs,
        },
      };
    } else {
      output = { protocol: 'PROTOCOL_RTMP', url: c.output.url };
    }
    return { streamId: row.id, name: row.name, input, output };
  }

  #status(row: StreamRow): StreamStatus {
    const rt = this.#d.runtime.get(row.id);
    const at = (ms: number) => new Date(ms).toISOString();
    if (row.desired_state === 'running') {
      if (!this.#d.gateway.isOnline(row.node_id)) {
        return { state: 'node_offline', message: `worker node ${row.node_id ?? '?'} is offline`, restarts: rt?.restarts ?? 0, nodeId: row.node_id, updatedAt: at(rt?.updatedAt ?? row.updated_at) };
      }
      if (rt) return { state: rt.state, message: rt.message, restarts: rt.restarts, nodeId: rt.nodeId, updatedAt: at(rt.updatedAt) };
      return { state: 'starting', message: '', restarts: 0, nodeId: row.node_id, updatedAt: at(row.updated_at) };
    }
    if (rt && rt.state === 'stopping') {
      return { state: 'stopping', message: rt.message, restarts: rt.restarts, nodeId: rt.nodeId, updatedAt: at(rt.updatedAt) };
    }
    if (row.last_error) {
      return { state: 'failed', message: row.last_error, restarts: rt?.restarts ?? 0, nodeId: row.node_id, updatedAt: at(rt?.updatedAt ?? row.updated_at) };
    }
    const message = rt?.state === 'stopped' ? rt.message : '';
    return { state: 'stopped', message, restarts: 0, nodeId: null, updatedAt: at(rt?.updatedAt ?? row.updated_at) };
  }

  #toView(row: StreamRow): StreamView {
    const c = this.#config(row);
    const output: OutputView =
      c.output.protocol === 'srt'
        ? {
            protocol: 'srt',
            url: c.output.url,
            srt: {
              mode: c.output.srt.mode,
              hasPassphrase: row.passphrase_enc !== null,
              pbkeylen: c.output.srt.pbkeylen,
              streamId: c.output.srt.streamId,
              latencyMs: c.output.srt.latencyMs,
            },
          }
        : { protocol: 'rtmp', url: c.output.url };
    const status = this.#status(row);
    const rt = this.#d.runtime.get(row.id);
    return {
      id: row.id,
      name: row.name,
      input: c.input,
      output,
      desiredState: row.desired_state,
      status,
      stats: status.state === 'streaming' ? (rt?.stats ?? null) : null,
      createdAt: new Date(row.created_at).toISOString(),
      updatedAt: new Date(row.updated_at).toISOString(),
    };
  }

  #publishStatus(ownerId: string, row: StreamRow): void {
    this.#d.events.publish(ownerId, {
      type: 'status',
      streamId: row.id,
      status: this.#status(row),
      desiredState: row.desired_state,
    });
  }
}

export function assertStreamId(id: string): string {
  if (!/^[0-9a-f-]{36}$/i.test(id)) throw notFound('stream not found');
  return id;
}
