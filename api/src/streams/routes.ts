import type { FastifyInstance } from 'fastify';
import { currentUser, requireUser } from '../auth/plugin.ts';
import { assertStreamId, type StreamService } from './service.ts';

interface IdParams {
  id: string;
}

// Every route takes the owner from the session (currentUser), never from the request.
export async function streamRoutes(app: FastifyInstance, deps: { streams: StreamService }): Promise<void> {
  const { streams } = deps;
  const opts = { preHandler: requireUser };

  app.get('/api/streams', opts, async (req) => streams.list(currentUser(req)));

  app.post('/api/streams', opts, async (req, reply) => {
    reply.code(201);
    return streams.create(currentUser(req), req.body);
  });

  app.get<{ Params: IdParams }>('/api/streams/:id', opts, async (req) =>
    streams.get(currentUser(req), assertStreamId(req.params.id)),
  );

  app.put<{ Params: IdParams }>('/api/streams/:id', opts, async (req) =>
    streams.update(currentUser(req), assertStreamId(req.params.id), req.body),
  );

  app.delete<{ Params: IdParams }>('/api/streams/:id', opts, async (req, reply) => {
    await streams.remove(currentUser(req), assertStreamId(req.params.id));
    reply.code(204);
  });

  app.post<{ Params: IdParams }>('/api/streams/:id/start', opts, async (req) =>
    streams.start(currentUser(req), assertStreamId(req.params.id)),
  );

  app.post<{ Params: IdParams }>('/api/streams/:id/stop', opts, async (req) =>
    streams.stop(currentUser(req), assertStreamId(req.params.id)),
  );

  app.get<{ Params: IdParams }>('/api/streams/:id/logs', opts, async (req) =>
    streams.logs(currentUser(req), assertStreamId(req.params.id)),
  );
}
