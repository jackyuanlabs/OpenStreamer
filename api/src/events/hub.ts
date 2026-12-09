import type { FastifyInstance } from 'fastify';
import type { WebSocket } from 'ws';
import { ClientMessageSchema, type ServerMessage } from '@openstreamer/shared';
import { originAllowed, SESSION_COOKIE } from '../auth/plugin.ts';
import type { SessionStore } from '../auth/sessions.ts';
import { forbidden, unauthorized } from '../errors.ts';
import type { EventPublisher, StreamService } from '../streams/service.ts';

interface Client {
  socket: WebSocket;
  userId: string;
  sessionToken: string;
  logSubscriptions: Set<string>;
}

const MAX_LOG_SUBSCRIPTIONS = 20;

/**
 * WebSocket fan-out. A connection belongs to exactly one user and only ever receives events
 * for that user's streams; log lines additionally require an explicit, ownership-checked
 * subscription.
 */
export class EventHub implements EventPublisher {
  readonly #byUser = new Map<string, Set<Client>>();

  publish(ownerId: string, message: ServerMessage): void {
    const clients = this.#byUser.get(ownerId);
    if (!clients) return;
    const data = JSON.stringify(message);
    for (const c of clients) {
      if (message.type === 'log' && !c.logSubscriptions.has(message.streamId)) continue;
      if (c.socket.readyState === c.socket.OPEN) c.socket.send(data);
    }
  }

  disconnectUser(userId: string): void {
    for (const c of this.#byUser.get(userId) ?? []) c.socket.close(4401, 'session ended');
  }

  register(
    app: FastifyInstance,
    deps: { sessions: SessionStore; streams: StreamService; allowedOrigins: string[] },
  ): void {
    app.get(
      '/api/events',
      {
        websocket: true,
        // Runs before the upgrade: unauthenticated or cross-site upgrades get a plain HTTP error.
        preValidation: async (req) => {
          if (!req.user) throw unauthorized();
          if (!originAllowed(req, deps.allowedOrigins)) throw forbidden('origin not allowed');
        },
      },
      (socket, req) => {
        const client: Client = {
          socket,
          userId: req.user!.id,
          sessionToken: req.cookies[SESSION_COOKIE] ?? '',
          logSubscriptions: new Set(),
        };
        this.#add(client);

        // Keep the connection alive through proxies and re-check the session periodically, so
        // logouts, password changes and disabled accounts take effect on open sockets too.
        const timer = setInterval(async () => {
          const session = await deps.sessions.resolve(client.sessionToken).catch(() => null);
          if (!session || session.user.id !== client.userId) {
            socket.close(4401, 'session ended');
            return;
          }
          socket.ping();
        }, 30_000);

        socket.on('message', async (raw) => {
          let msg;
          try {
            msg = ClientMessageSchema.parse(JSON.parse(raw.toString()));
          } catch {
            this.#send(client, { type: 'error', message: 'invalid message' });
            return;
          }
          if (msg.type === 'unsubscribe_logs') {
            client.logSubscriptions.delete(msg.streamId);
            return;
          }
          // Same answer for "missing" and "someone else's": no information leak.
          if (client.logSubscriptions.size >= MAX_LOG_SUBSCRIPTIONS || !(await deps.streams.owns(client.userId, msg.streamId))) {
            this.#send(client, { type: 'error', message: 'stream not found' });
            return;
          }
          client.logSubscriptions.add(msg.streamId);
          const user = req.user!;
          this.#send(client, { type: 'logs', streamId: msg.streamId, entries: await deps.streams.logs(user, msg.streamId) });
        });

        socket.on('close', () => {
          clearInterval(timer);
          this.#remove(client);
        });
      },
    );
  }

  #send(c: Client, m: ServerMessage): void {
    if (c.socket.readyState === c.socket.OPEN) c.socket.send(JSON.stringify(m));
  }

  #add(c: Client): void {
    let set = this.#byUser.get(c.userId);
    if (!set) this.#byUser.set(c.userId, (set = new Set()));
    set.add(c);
  }

  #remove(c: Client): void {
    const set = this.#byUser.get(c.userId);
    set?.delete(c);
    if (set && set.size === 0) this.#byUser.delete(c.userId);
  }
}
