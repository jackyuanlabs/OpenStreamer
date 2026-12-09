import type { Kysely } from 'kysely';
import type { Database, StreamRow } from '../db/schema.ts';

/**
 * Tenant-scoped access to streams: EVERY method requires the owner's id and filters by it.
 * Route handlers only ever get stream data through this class, with the owner id taken from the
 * session, so one user can never read or change another user's streams.
 */
export class StreamRepository {
  readonly #db: Kysely<Database>;

  constructor(db: Kysely<Database>) {
    this.#db = db;
  }

  list(ownerId: string): Promise<StreamRow[]> {
    return this.#db
      .selectFrom('streams')
      .selectAll()
      .where('owner_id', '=', ownerId)
      .orderBy('created_at')
      .execute();
  }

  get(ownerId: string, id: string): Promise<StreamRow | undefined> {
    return this.#db
      .selectFrom('streams')
      .selectAll()
      .where('owner_id', '=', ownerId)
      .where('id', '=', id)
      .executeTakeFirst();
  }

  async count(ownerId: string): Promise<number> {
    const r = await this.#db
      .selectFrom('streams')
      .select((eb) => eb.fn.countAll<number>().as('n'))
      .where('owner_id', '=', ownerId)
      .executeTakeFirst();
    return Number(r?.n ?? 0);
  }

  async insert(row: StreamRow): Promise<void> {
    await this.#db.insertInto('streams').values(row).execute();
  }

  async update(
    ownerId: string,
    id: string,
    values: Partial<Omit<StreamRow, 'id' | 'owner_id' | 'created_at'>>,
  ): Promise<boolean> {
    const r = await this.#db
      .updateTable('streams')
      .set({ ...values, updated_at: Date.now() })
      .where('owner_id', '=', ownerId)
      .where('id', '=', id)
      .executeTakeFirst();
    return Number(r.numUpdatedRows) > 0;
  }

  async delete(ownerId: string, id: string): Promise<boolean> {
    const r = await this.#db
      .deleteFrom('streams')
      .where('owner_id', '=', ownerId)
      .where('id', '=', id)
      .executeTakeFirst();
    return Number(r.numDeletedRows) > 0;
  }
}

export type StreamWithOwner = StreamRow & { media_dir: string };

/**
 * Cross-tenant queries for system processes only (node gateway events, reconciliation,
 * scheduling, admin actions). Never handed to request handlers.
 */
export class StreamSystemQueries {
  readonly #db: Kysely<Database>;

  constructor(db: Kysely<Database>) {
    this.#db = db;
  }

  getWithOwner(id: string): Promise<StreamWithOwner | undefined> {
    return this.#db
      .selectFrom('streams')
      .innerJoin('users', 'users.id', 'streams.owner_id')
      .selectAll('streams')
      .select('users.media_dir')
      .where('streams.id', '=', id)
      .executeTakeFirst();
  }

  /** Streams that should be running on a node (all owners). */
  desiredOnNode(nodeId: string): Promise<StreamWithOwner[]> {
    return this.#db
      .selectFrom('streams')
      .innerJoin('users', 'users.id', 'streams.owner_id')
      .selectAll('streams')
      .select('users.media_dir')
      .where('streams.node_id', '=', nodeId)
      .where('streams.desired_state', '=', 'running')
      .where('users.disabled', '=', 0)
      .execute();
  }

  runningForOwner(ownerId: string): Promise<StreamRow[]> {
    return this.#db
      .selectFrom('streams')
      .selectAll()
      .where('owner_id', '=', ownerId)
      .where('desired_state', '=', 'running')
      .execute();
  }

  async setDesired(id: string, desired: 'running' | 'stopped', lastError: string | null): Promise<void> {
    await this.#db
      .updateTable('streams')
      .set({ desired_state: desired, last_error: lastError, updated_at: Date.now() })
      .where('id', '=', id)
      .execute();
  }
}
