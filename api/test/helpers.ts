import { randomUUID } from 'node:crypto';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import * as grpc from '@grpc/grpc-js';
import * as protoLoader from '@grpc/proto-loader';
import WebSocket from 'ws';
import type { ServerMessage } from '@openstreamer/shared';
import { buildApp, type App } from '../src/app.ts';
import { configFromObject } from '../src/config.ts';
import { NODE_PROTO, PROTO_LOADER_OPTIONS, type NodeCommand, type NodeEvent } from '../src/nodes/protocol.ts';

export const NODE_TOKEN = 'test-node-token-0123456789';

export interface TestEnv {
  service: App;
  httpPort: number;
  gatewayPort: number;
  baseUrl: string;
  close(): Promise<void>;
}

export async function startApp(): Promise<TestEnv> {
  const dir = mkdtempSync(path.join(tmpdir(), 'os-api-'));
  const config = configFromObject(
    {
      http: { host: '127.0.0.1', port: 0 },
      dataDir: dir,
      webDist: '',
      nodeGateway: { listen: '127.0.0.1:0', nodes: { 'node-1': NODE_TOKEN }, heartbeatTtlMs: 1500 },
      defaults: { userMaxStreams: 5 },
    },
    dir,
  );
  const service = await buildApp(config, { dbFile: ':memory:', logger: false });
  const { httpPort, gatewayPort } = await service.listen();
  return {
    service,
    httpPort,
    gatewayPort,
    baseUrl: `http://127.0.0.1:${httpPort}`,
    async close() {
      await service.close();
      rmSync(dir, { recursive: true, force: true });
    },
  };
}

/** A logged-in browser-like client (session cookie + CSRF header). */
export class Client {
  readonly env: TestEnv;
  cookie = '';
  csrf = '';
  userId = '';

  constructor(env: TestEnv) {
    this.env = env;
  }

  static async login(env: TestEnv, username: string, password: string): Promise<Client> {
    const c = new Client(env);
    const res = await c.request('POST', '/api/auth/login', { username, password });
    if (res.status !== 200) throw new Error(`login failed: ${res.status}`);
    return c;
  }

  async request(method: string, url: string, body?: unknown, opts: { csrf?: boolean } = {}) {
    const headers: Record<string, string> = {};
    if (body !== undefined) headers['content-type'] = 'application/json';
    if (this.cookie) headers.cookie = this.cookie;
    if (this.csrf && opts.csrf !== false) headers['x-csrf-token'] = this.csrf;
    const res = await fetch(this.env.baseUrl + url, {
      method,
      headers,
      body: body === undefined ? undefined : JSON.stringify(body),
    });
    const setCookie = res.headers.get('set-cookie');
    if (setCookie?.startsWith('os_session=')) this.cookie = setCookie.split(';')[0]!;
    const text = await res.text();
    const json = text ? JSON.parse(text) : null;
    if (json?.csrfToken) {
      this.csrf = json.csrfToken;
      this.userId = json.user.id;
    }
    return { status: res.status, body: json, text };
  }

  /** Opens /api/events and collects messages. */
  async connectEvents(): Promise<EventsClient> {
    const ws = new WebSocket(`ws://127.0.0.1:${this.env.httpPort}/api/events`, {
      headers: { cookie: this.cookie, origin: this.env.baseUrl },
    });
    await new Promise<void>((resolve, reject) => {
      ws.once('open', () => resolve());
      ws.once('error', reject);
      ws.once('unexpected-response', (_req, res) => reject(new Error(`ws upgrade rejected: ${res.statusCode}`)));
    });
    return new EventsClient(ws);
  }
}

export class EventsClient {
  readonly ws: WebSocket;
  readonly messages: ServerMessage[] = [];

  constructor(ws: WebSocket) {
    this.ws = ws;
    ws.on('message', (data) => this.messages.push(JSON.parse(data.toString())));
  }

  send(msg: unknown): void {
    this.ws.send(JSON.stringify(msg));
  }

  async waitFor(pred: (m: ServerMessage) => boolean, timeoutMs = 3000): Promise<ServerMessage> {
    return waitUntil(() => this.messages.find(pred), timeoutMs, 'websocket message');
  }

  close(): void {
    this.ws.close();
  }
}

export async function waitUntil<T>(
  fn: () => T | undefined | null | false | Promise<T | undefined | null | false>,
  timeoutMs = 3000,
  what = 'condition',
): Promise<T> {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const v = await fn();
    if (v) return v;
    if (Date.now() > deadline) throw new Error(`timed out waiting for ${what}`);
    await new Promise((r) => setTimeout(r, 20));
  }
}

/** Acts as an OpenStreamerManager: registers over gRPC, records commands, sends events. */
export class FakeManager {
  readonly commands: NodeCommand[] = [];
  readonly call: grpc.ClientDuplexStream<NodeEvent, NodeCommand>;
  readonly client: grpc.Client;
  status: grpc.StatusObject | null = null;
  readonly #heartbeat: NodeJS.Timeout | null;

  readonly instanceId: string;

  constructor(
    gatewayPort: number,
    opts: { nodeId?: string; token?: string; heartbeats?: boolean; instanceId?: string } = {},
  ) {
    this.instanceId = opts.instanceId ?? randomUUID();
    const def = protoLoader.loadSync(NODE_PROTO, PROTO_LOADER_OPTIONS);
    const pkg = grpc.loadPackageDefinition(def) as any;
    const Ctor = pkg.openstreamer.v1.NodeControl;
    this.client = new Ctor(`127.0.0.1:${gatewayPort}`, grpc.credentials.createInsecure());
    const md = new grpc.Metadata();
    md.set('authorization', `Bearer ${opts.token ?? NODE_TOKEN}`);
    this.call = (this.client as any).Connect(md);
    this.call.on('data', (c: NodeCommand) => this.commands.push(c));
    this.call.on('status', (s: grpc.StatusObject) => (this.status = s));
    this.call.on('error', () => undefined);
    this.call.write({
      register: {
        nodeId: opts.nodeId ?? 'node-1',
        hostname: 'test-host',
        version: 'test',
        cpuCores: 8,
        memoryTotalBytes: 16e9,
        maxStreams: 4,
        mediaRoot: 'D:/Media',
        listenPortMin: 9000,
        listenPortMax: 9099,
        running: [],
        instanceId: this.instanceId,
      },
    });
    let seq = 0;
    this.#heartbeat =
      opts.heartbeats === false
        ? null
        : setInterval(() => {
            if (!this.status) {
              this.send({ heartbeat: { seq: ++seq, cpuPercent: 5, memoryUsedBytes: 1e9, memoryTotalBytes: 16e9, streamCount: 0 } });
            }
          }, 300);
  }

  send(ev: NodeEvent): void {
    this.call.write(ev);
  }

  status_(streamId: string, state: string, message = ''): void {
    this.send({ status: { streamId, state: state as any, message, restarts: 0, pid: 1234 } });
  }

  async waitForCommand<K extends string>(kind: K, timeoutMs = 3000): Promise<any> {
    return waitUntil(() => this.commands.find((c) => kind in c), timeoutMs, `${kind} command`);
  }

  close(): void {
    if (this.#heartbeat) clearInterval(this.#heartbeat);
    this.call.end();
    this.client.close();
  }
}
