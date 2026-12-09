import { existsSync, readFileSync } from 'node:fs';
import path from 'node:path';
import cookie from '@fastify/cookie';
import helmet from '@fastify/helmet';
import rateLimit from '@fastify/rate-limit';
import fastifyStatic from '@fastify/static';
import websocket from '@fastify/websocket';
import Fastify, { type FastifyInstance, type FastifyServerOptions } from 'fastify';
import { ZodError } from 'zod';
import type { ApiError } from '@openstreamer/shared';
import { registerAuth } from './auth/plugin.ts';
import { authRoutes } from './auth/routes.ts';
import { SessionStore } from './auth/sessions.ts';
import { resolvePath, type Config } from './config.ts';
import { openDatabase, type Db } from './db/index.ts';
import { HttpError } from './errors.ts';
import { EventHub } from './events/hub.ts';
import { NodeGateway } from './nodes/gateway.ts';
import { SecretBox } from './security/crypto.ts';
import { StreamRepository, StreamSystemQueries } from './streams/repository.ts';
import { streamRoutes } from './streams/routes.ts';
import { RuntimeStore } from './streams/runtime.ts';
import { StreamService } from './streams/service.ts';
import { UserRepository } from './users/repository.ts';
import { adminRoutes } from './users/routes.ts';

export interface AppOptions {
  /** Override the database file (tests use ':memory:'). */
  dbFile?: string;
  logger?: FastifyServerOptions['logger'];
}

export interface App {
  app: FastifyInstance;
  db: Db;
  users: UserRepository;
  gateway: NodeGateway;
  /** Starts the node gateway and the HTTP server; returns their ports. */
  listen(): Promise<{ httpPort: number; gatewayPort: number }>;
  close(): Promise<void>;
}

export async function buildApp(config: Config, options: AppOptions = {}): Promise<App> {
  const dataDir = resolvePath(config, config.dataDir);
  const db = await openDatabase(options.dbFile ?? path.join(dataDir, 'openstreamer.db'));
  const secrets = SecretBox.load(config.secretKey, dataDir);

  const tls = config.http.tls.cert
    ? {
        cert: readFileSync(resolvePath(config, config.http.tls.cert)),
        key: readFileSync(resolvePath(config, config.http.tls.key)),
      }
    : null;
  const secureCookie =
    config.session.secureCookie === 'auto' ? tls !== null || config.http.trustProxy : config.session.secureCookie;

  const app = Fastify({
    logger: options.logger ?? { level: 'info' },
    trustProxy: config.http.trustProxy,
    bodyLimit: 256 * 1024,
    ...(tls ? { https: tls } : {}),
  }) as unknown as FastifyInstance;

  await app.register(cookie);
  await app.register(helmet, {
    contentSecurityPolicy: {
      directives: {
        // Over plain HTTP (dev, or TLS at a proxy without trustProxy) this would break the page.
        upgradeInsecureRequests: tls || config.http.trustProxy ? [] : null,
      },
    },
    hsts: tls !== null || config.http.trustProxy,
  });
  await app.register(rateLimit, { global: false });
  await app.register(websocket, { options: { maxPayload: 64 * 1024 } });

  const users = new UserRepository(db.kysely);
  const sessions = new SessionStore(db.kysely, config.session.ttlHours, config.session.idleHours);
  const gwTls = config.nodeGateway.tls;
  const gateway = new NodeGateway({
    listen: config.nodeGateway.listen,
    tls: {
      enabled: gwTls.enabled,
      cert: gwTls.cert && resolvePath(config, gwTls.cert),
      key: gwTls.key && resolvePath(config, gwTls.key),
      clientCa: gwTls.clientCa && resolvePath(config, gwTls.clientCa),
    },
    nodes: config.nodeGateway.nodes,
    heartbeatTtlMs: config.nodeGateway.heartbeatTtlMs,
    logger: app.log,
  });
  const hub = new EventHub();
  const streams = new StreamService({
    repo: new StreamRepository(db.kysely),
    system: new StreamSystemQueries(db.kysely),
    runtime: new RuntimeStore(),
    gateway,
    secrets,
    events: hub,
    logger: app.log,
  });
  gateway.setHandlers(streams);

  app.setErrorHandler((err, req, reply) => {
    if (err instanceof ZodError) {
      const body: ApiError = {
        error: 'invalid request',
        issues: err.issues.map((i) => ({ path: i.path.join('.'), message: i.message })),
      };
      return reply.code(400).send(body);
    }
    if (err instanceof HttpError) return reply.code(err.statusCode).send({ error: err.message } satisfies ApiError);
    const status = (err as { statusCode?: number }).statusCode;
    if (status && status >= 400 && status < 500) {
      return reply.code(status).send({ error: (err as Error).message } satisfies ApiError);
    }
    req.log.error({ err }, 'unhandled error');
    return reply.code(500).send({ error: 'internal error' } satisfies ApiError);
  });

  registerAuth(app, { sessions, allowedOrigins: config.allowedOrigins });
  await authRoutes(app, { users, sessions, secureCookie });
  await streamRoutes(app, { streams });
  await adminRoutes(app, { users, sessions, streams, hub, gateway, defaultMaxStreams: config.defaults.userMaxStreams });
  hub.register(app, { sessions, streams, allowedOrigins: config.allowedOrigins });
  app.get('/api/health', async () => ({ ok: true, nodes: gateway.onlineNodes().length }));

  // The built web UI (single-page app) from the same origin.
  const webDist = config.webDist ? resolvePath(config, config.webDist) : '';
  if (webDist && existsSync(path.join(webDist, 'index.html'))) {
    await app.register(fastifyStatic, { root: webDist, wildcard: true });
    app.setNotFoundHandler((req, reply) => {
      if (req.method === 'GET' && !req.url.startsWith('/api/')) return reply.sendFile('index.html');
      return reply.code(404).send({ error: 'not found' } satisfies ApiError);
    });
  } else {
    app.log.warn({ webDist }, 'web UI not built; serving the API only');
  }

  const sessionPurge = setInterval(() => void sessions.purgeExpired().catch(() => undefined), 3_600_000);
  sessionPurge.unref();

  return {
    app,
    db,
    users,
    gateway,
    async listen() {
      const gatewayPort = await gateway.start();
      await app.listen({ host: config.http.host, port: config.http.port });
      const addr = app.server.address();
      const httpPort = typeof addr === 'object' && addr ? addr.port : config.http.port;
      return { httpPort, gatewayPort };
    },
    async close() {
      clearInterval(sessionPurge);
      await gateway.stop();
      await app.close();
      await db.close();
    },
  };
}
