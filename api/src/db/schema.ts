import type { Generated, Insertable, Selectable, Updateable } from 'kysely';

export interface UsersTable {
  id: string;
  username: string;
  password_hash: string;
  role: 'admin' | 'user';
  media_dir: string;
  max_streams: number;
  disabled: number; // 0 / 1
  created_at: number; // unix ms
  updated_at: number;
}

export interface SessionsTable {
  id_hash: string; // sha256 of the cookie value; the raw token is never stored
  user_id: string;
  csrf_token: string;
  created_at: number;
  expires_at: number;
  last_seen_at: number;
}

export interface StreamsTable {
  id: string;
  owner_id: string;
  name: string;
  config_json: string; // StreamConfig without the SRT passphrase
  passphrase_enc: string | null; // AES-256-GCM, see security/secrets.ts
  desired_state: 'running' | 'stopped';
  node_id: string | null;
  last_error: string | null;
  created_at: number;
  updated_at: number;
}

export interface Database {
  users: UsersTable;
  sessions: SessionsTable;
  streams: StreamsTable;
  kysely_migration: { name: string; timestamp: string };
  kysely_migration_lock: { id: string; is_locked: Generated<number> };
}

export type UserRow = Selectable<UsersTable>;
export type NewUser = Insertable<UsersTable>;
export type UserUpdate = Updateable<UsersTable>;
export type StreamRow = Selectable<StreamsTable>;
export type SessionRow = Selectable<SessionsTable>;
