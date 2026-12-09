// gRPC server (NodeControl) that the Manager Service of every worker machine dials into.
import { readFileSync } from 'node:fs';
import * as grpc from '@grpc/grpc-js';
import * as protoLoader from '@grpc/proto-loader';
import type { FastifyBaseLogger } from 'fastify';
import { safeEqual } from '../security/crypto.ts';
import {
  NODE_PROTO,
  PROTO_LOADER_OPTIONS,
  type NodeCommand,
  type NodeEvent,
  type NodeRegister,
  type NodeStreamStatus,
  type ProtoLogLevel,
  type ProtoStreamConfig,
  type ProtoStreamStats,
} from './protocol.ts';

export interface NodeInfo {
  nodeId: string;
  hostname: string;
  version: string;
  cpuCores: number;
  memoryTotalBytes: number;
  maxStreams: number;
  mediaRoot: string;
  listenPortMin: number;
  listenPortMax: number;
  connectedAt: number;
  lastHeartbeatAt: number;
  cpuPercent: number;
  memoryUsedBytes: number;
  streamCount: number;
}

export interface GatewayHandlers {
  /** A node (re)connected. Returns the complete set of streams it should be running. */
  onNodeOnline(nodeId: string, running: NodeStreamStatus[]): Promise<ProtoStreamConfig[]>;
  onNodeOffline(nodeId: string): void;
  onStatus(nodeId: string, status: NodeStreamStatus): void;
  onStats(nodeId: string, streamId: string, stats: ProtoStreamStats): void;
  onLog(nodeId: string, streamId: string, level: ProtoLogLevel, message: string, unixMs: number): void;
}

export interface GatewayOptions {
  listen: string;
  tls: { enabled: boolean; cert: string; key: string; clientCa: string };
  nodes: Record<string, string>; // node id -> token
  heartbeatTtlMs: number;
  logger: FastifyBaseLogger;
}

type Call = grpc.ServerDuplexStream<NodeEvent, NodeCommand>;

interface NodeSession {
  info: NodeInfo;
  call: Call;
  instanceId: string;
  peer: string;
}

export class NodeGateway {
  readonly #opts: GatewayOptions;
  readonly #log: FastifyBaseLogger;
  readonly #sessions = new Map<string, NodeSession>();
  #handlers: GatewayHandlers | null = null;
  #server: grpc.Server | null = null;
  #ttlTimer: NodeJS.Timeout | null = null;

  constructor(opts: GatewayOptions) {
    this.#opts = opts;
    this.#log = opts.logger.child({ component: 'node-gateway' });
  }

  setHandlers(handlers: GatewayHandlers): void {
    this.#handlers = handlers;
  }

  /** Starts listening; resolves with the bound port. */
  async start(): Promise<number> {
    const def = protoLoader.loadSync(NODE_PROTO, PROTO_LOADER_OPTIONS);
    const pkg = grpc.loadPackageDefinition(def) as any;
    const service = pkg.openstreamer.v1.NodeControl.service as grpc.ServiceDefinition;

    this.#server = new grpc.Server({
      'grpc.keepalive_permit_without_calls': 1,
      'grpc.http2.min_ping_interval_without_data_ms': 10_000,
      'grpc.max_receive_message_length': 4 * 1024 * 1024,
    });
    this.#server.addService(service, { Connect: (call: Call) => this.#onConnect(call) });

    const port = await new Promise<number>((resolve, reject) =>
      this.#server!.bindAsync(this.#opts.listen, this.#credentials(), (err, p) => (err ? reject(err) : resolve(p))),
    );
    this.#ttlTimer = setInterval(() => this.#checkHeartbeats(), 1000);
    this.#ttlTimer.unref();
    this.#log.info({ port, tls: this.#opts.tls.enabled, nodes: Object.keys(this.#opts.nodes) }, 'node gateway listening');
    return port;
  }

  async stop(): Promise<void> {
    if (this.#ttlTimer) clearInterval(this.#ttlTimer);
    for (const s of this.#sessions.values()) s.call.end();
    this.#sessions.clear();
    const server = this.#server;
    this.#server = null;
    if (!server) return;
    await new Promise<void>((resolve) => {
      const timer = setTimeout(() => {
        server.forceShutdown();
        resolve();
      }, 2000);
      server.tryShutdown(() => {
        clearTimeout(timer);
        resolve();
      });
    });
  }

  isOnline(nodeId: string | null | undefined): boolean {
    return !!nodeId && this.#sessions.has(nodeId);
  }

  onlineNodes(): NodeInfo[] {
    return [...this.#sessions.values()].map((s) => ({ ...s.info }));
  }

  send(nodeId: string, command: NodeCommand): boolean {
    const s = this.#sessions.get(nodeId);
    if (!s) return false;
    s.call.write(command);
    return true;
  }

  #credentials(): grpc.ServerCredentials {
    const tls = this.#opts.tls;
    if (!tls.enabled) return grpc.ServerCredentials.createInsecure();
    const ca = tls.clientCa ? readFileSync(tls.clientCa) : null;
    return grpc.ServerCredentials.createSsl(
      ca,
      [{ cert_chain: readFileSync(tls.cert), private_key: readFileSync(tls.key) }],
      !!ca, // require and verify client certificates (mutual TLS)
    );
  }

  #tokenIsKnown(token: string): boolean {
    let found = false;
    for (const t of Object.values(this.#opts.nodes)) found = safeEqual(t, token) || found;
    return found;
  }

  #onConnect(call: Call): void {
    const auth = call.metadata.get('authorization')[0];
    const token = typeof auth === 'string' && auth.startsWith('Bearer ') ? auth.slice(7) : '';
    const peer = call.getPeer();
    const fail = (code: grpc.status, details: string) => {
      this.#log.warn({ peer, details }, 'rejecting node connection');
      call.emit('error', { code, details });
    };
    if (!token || !this.#tokenIsKnown(token)) {
      fail(grpc.status.UNAUTHENTICATED, 'invalid node token');
      return;
    }

    let session: NodeSession | null = null;
    let closed = false;
    const onClosed = () => {
      if (closed) return;
      closed = true;
      if (session && this.#sessions.get(session.info.nodeId) === session) {
        this.#sessions.delete(session.info.nodeId);
        this.#log.warn({ nodeId: session.info.nodeId }, 'node disconnected');
        this.#handlers?.onNodeOffline(session.info.nodeId);
      }
    };
    call.on('end', () => {
      onClosed();
      call.end();
    });
    call.on('error', onClosed);
    call.on('cancelled', onClosed);
    call.on('close', onClosed);

    call.on('data', (ev: NodeEvent) => {
      if (closed) return;
      if (!session) {
        if (!ev.register) return fail(grpc.status.INVALID_ARGUMENT, 'expected NodeRegister first');
        const reg = ev.register;
        const expected = this.#opts.nodes[reg.nodeId];
        if (!expected || !safeEqual(expected, token)) {
          return fail(grpc.status.PERMISSION_DENIED, 'token does not belong to this node id');
        }
        const previous = this.#sessions.get(reg.nodeId);
        if (previous && previous.instanceId !== (reg.instanceId ?? '')) {
          // A second manager process with the same node id (e.g. started twice, or a copied
          // manager.json). Letting it replace the first would make both run every stream of the
          // node and fight over its listener ports, so keep the established one.
          return fail(
            grpc.status.ALREADY_EXISTS,
            `node id '${reg.nodeId}' is already connected from ${previous.info.hostname} (${previous.peer}); ` +
              'stop the other manager or give each manager its own node id',
          );
        }
        session = { info: this.#infoFrom(reg), call, instanceId: reg.instanceId ?? '', peer };
        this.#sessions.set(reg.nodeId, session);
        if (previous) {
          this.#log.warn({ nodeId: reg.nodeId }, 'node reconnected; closing its previous connection');
          previous.call.end();
        }
        this.#log.info(
          { nodeId: reg.nodeId, hostname: reg.hostname, version: reg.version, running: reg.running.length, peer },
          'node registered',
        );
        const s = session;
        this.#handlers
          ?.onNodeOnline(reg.nodeId, reg.running)
          .then((desired) => {
            if (this.#sessions.get(reg.nodeId) === s) call.write({ reconcile: { desired } });
          })
          .catch((err) => this.#log.error({ err, nodeId: reg.nodeId }, 'reconcile failed'));
        return;
      }

      const nodeId = session.info.nodeId;
      session.info.lastHeartbeatAt = Date.now(); // any message proves liveness
      switch (ev.event) {
        case 'heartbeat': {
          const hb = ev.heartbeat!;
          session.info.cpuPercent = hb.cpuPercent;
          session.info.memoryUsedBytes = hb.memoryUsedBytes;
          session.info.memoryTotalBytes = hb.memoryTotalBytes || session.info.memoryTotalBytes;
          session.info.streamCount = hb.streamCount;
          break;
        }
        case 'status':
          this.#handlers?.onStatus(nodeId, ev.status!);
          break;
        case 'stats':
          if (ev.stats?.stats) this.#handlers?.onStats(nodeId, ev.stats.streamId, ev.stats.stats);
          break;
        case 'log':
          this.#handlers?.onLog(nodeId, ev.log!.streamId, ev.log!.level, ev.log!.message, ev.log!.unixMs);
          break;
        default:
          break;
      }
    });
  }

  #infoFrom(reg: NodeRegister): NodeInfo {
    const now = Date.now();
    return {
      nodeId: reg.nodeId,
      hostname: reg.hostname,
      version: reg.version,
      cpuCores: reg.cpuCores,
      memoryTotalBytes: reg.memoryTotalBytes,
      maxStreams: reg.maxStreams,
      mediaRoot: reg.mediaRoot,
      listenPortMin: reg.listenPortMin,
      listenPortMax: reg.listenPortMax,
      connectedAt: now,
      lastHeartbeatAt: now,
      cpuPercent: 0,
      memoryUsedBytes: 0,
      streamCount: reg.running.length,
    };
  }

  #checkHeartbeats(): void {
    const now = Date.now();
    for (const [nodeId, s] of this.#sessions) {
      if (now - s.info.lastHeartbeatAt > this.#opts.heartbeatTtlMs) {
        this.#log.warn({ nodeId, ttlMs: this.#opts.heartbeatTtlMs }, 'node heartbeat timeout');
        this.#sessions.delete(nodeId);
        s.call.emit('error', { code: grpc.status.DEADLINE_EXCEEDED, details: 'heartbeat timeout' });
        this.#handlers?.onNodeOffline(nodeId);
      }
    }
  }
}
