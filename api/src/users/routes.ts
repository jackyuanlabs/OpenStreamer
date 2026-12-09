import type { FastifyInstance } from 'fastify';
import { CreateUserSchema, UpdateUserSchema } from '@openstreamer/shared';
import { currentUser, requireAdmin } from '../auth/plugin.ts';
import type { SessionStore } from '../auth/sessions.ts';
import { badRequest } from '../errors.ts';
import type { EventHub } from '../events/hub.ts';
import type { NodeGateway } from '../nodes/gateway.ts';
import type { StreamService } from '../streams/service.ts';
import { toUserView, type UserRepository } from './repository.ts';

export interface AdminRouteDeps {
  users: UserRepository;
  sessions: SessionStore;
  streams: StreamService;
  hub: EventHub;
  gateway: NodeGateway;
  defaultMaxStreams: number;
}

// User management. Administrators manage accounts; they still only see their own streams.
export async function adminRoutes(app: FastifyInstance, deps: AdminRouteDeps): Promise<void> {
  const opts = { preHandler: requireAdmin };

  app.get('/api/admin/users', opts, async () => (await deps.users.list()).map(toUserView));

  app.post('/api/admin/users', opts, async (req, reply) => {
    const input = CreateUserSchema.parse(req.body);
    const user = await deps.users.create({
      username: input.username,
      password: input.password,
      role: input.role,
      maxStreams: input.maxStreams ?? deps.defaultMaxStreams,
    });
    req.log.info({ userId: user.id, by: currentUser(req).id }, 'user created');
    reply.code(201);
    return toUserView(user);
  });

  app.patch<{ Params: { id: string } }>('/api/admin/users/:id', opts, async (req) => {
    const me = currentUser(req);
    const changes = UpdateUserSchema.parse(req.body);
    if (req.params.id === me.id && (changes.disabled === true || (changes.role && changes.role !== 'admin'))) {
      throw badRequest('you cannot disable or demote your own account');
    }
    const user = await deps.users.update(req.params.id, changes);
    if (changes.disabled === true || changes.password !== undefined) {
      await deps.sessions.destroyAllForUser(user.id);
      deps.hub.disconnectUser(user.id);
    }
    if (changes.disabled === true) await deps.streams.stopAllForOwner(user.id);
    req.log.info({ userId: user.id, by: me.id, fields: Object.keys(changes) }, 'user updated');
    return toUserView(user);
  });

  // Worker machines currently connected (operational view; contains no stream data).
  app.get('/api/admin/nodes', opts, async () => deps.gateway.onlineNodes());
}
