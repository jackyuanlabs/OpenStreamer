// Schemas and types shared by the API Service (validation) and the web UI (forms, rendering).
import { z } from 'zod';

// ---------------------------------------------------------------------------------------------
// Users
// ---------------------------------------------------------------------------------------------

export const ROLES = ['admin', 'user'] as const;
export type Role = (typeof ROLES)[number];

// Usernames double as the user's media folder name on worker machines: keep them filesystem-safe.
export const UsernameSchema = z
  .string()
  .trim()
  .toLowerCase()
  .regex(/^[a-z0-9][a-z0-9_.-]{2,31}$/, '3-32 characters: letters, digits, "_", "." or "-"');

export const PasswordSchema = z.string().min(10, 'at least 10 characters').max(256);

export const LoginSchema = z.object({
  username: z.string().trim().min(1).max(64),
  password: z.string().min(1).max(256),
});
export type LoginInput = z.infer<typeof LoginSchema>;

export const CreateUserSchema = z.object({
  username: UsernameSchema,
  password: PasswordSchema,
  role: z.enum(ROLES).default('user'),
  maxStreams: z.number().int().min(0).max(1000).optional(),
});
export type CreateUserInput = z.input<typeof CreateUserSchema>;

export const UpdateUserSchema = z.object({
  password: PasswordSchema.optional(),
  role: z.enum(ROLES).optional(),
  maxStreams: z.number().int().min(0).max(1000).optional(),
  disabled: z.boolean().optional(),
});
export type UpdateUserInput = z.infer<typeof UpdateUserSchema>;

export interface UserView {
  id: string;
  username: string;
  role: Role;
  mediaDir: string;
  maxStreams: number;
  disabled: boolean;
  createdAt: string;
}

export interface MeResponse {
  user: UserView;
  csrfToken: string;
}

// ---------------------------------------------------------------------------------------------
// Streams
// ---------------------------------------------------------------------------------------------

export const INPUT_URL_SCHEMES = ['rtmp', 'rtmps', 'srt', 'udp', 'rtp', 'tcp'] as const;
export const SRT_MODES = ['caller', 'listener', 'rendezvous'] as const;
export type SrtMode = (typeof SRT_MODES)[number];
export const PBKEYLENS = [0, 16, 24, 32] as const;  // 0 = libsrt default (AES-128)

export function urlScheme(url: string): string {
  const m = /^([a-zA-Z][a-zA-Z0-9+.-]*):\/\//.exec(url);
  return m?.[1]?.toLowerCase() ?? '';
}

function parseHostPort(url: string): { host: string; port: number } | null {
  try {
    const u = new URL(url);
    const port = Number(u.port);
    if (!u.hostname || !Number.isInteger(port) || port < 1 || port > 65535) return null;
    return { host: u.hostname, port };
  } catch {
    return null;
  }
}

/** Port of an srt://host:port URL, or null. */
export function srtPort(url: string): number | null {
  return parseHostPort(url)?.port ?? null;
}

// A path below the user's media folder: relative, no "..", no drive letters or UNC prefixes.
const MediaPathSchema = z
  .string()
  .trim()
  .min(1, 'required')
  .max(1024)
  .refine((p) => !/^([a-zA-Z]:|[\\/])/.test(p), 'must be relative to your media folder')
  .refine((p) => !p.split(/[\\/]+/).includes('..'), 'must not contain ".."')
  .refine((p) => !/[\u0000-\u001f]/.test(p), 'contains control characters');

const InputUrlSchema = z
  .string()
  .trim()
  .min(1, 'required')
  .max(2048)
  .refine((u) => (INPUT_URL_SCHEMES as readonly string[]).includes(urlScheme(u)),
    `scheme must be one of ${INPUT_URL_SCHEMES.join(', ')}`);

export const InputSchema = z.discriminatedUnion('kind', [
  z.object({
    kind: z.literal('file'),
    path: MediaPathSchema,
    loop: z.boolean().default(false),
    realtime: z.boolean().default(true), // ffmpeg -re
  }),
  z.object({
    kind: z.literal('url'),
    url: InputUrlSchema,
  }),
]);
export type StreamInputSource = z.infer<typeof InputSchema>;

// Passphrase on create/update: omitted = keep the stored one, null = remove, string = set.
export const PassphraseSchema = z
  .string()
  .min(10, 'SRT passphrases are 10 to 79 characters')
  .max(79, 'SRT passphrases are 10 to 79 characters');

export const SrtSettingsSchema = z.object({
  mode: z.enum(SRT_MODES).default('caller'),
  passphrase: PassphraseSchema.nullable().optional(),
  pbkeylen: z.union([z.literal(0), z.literal(16), z.literal(24), z.literal(32)]).default(0),
  streamId: z.string().max(512).default(''),
  latencyMs: z.number().int().min(0).max(60_000).default(0),
});

export const OutputSchema = z.discriminatedUnion('protocol', [
  z.object({
    protocol: z.literal('srt'),
    url: z
      .string()
      .trim()
      .refine((u) => urlScheme(u) === 'srt', 'must start with srt://')
      .refine((u) => !u.includes('?'), 'put SRT options in the SRT settings, not in the URL')
      .refine((u) => parseHostPort(u) !== null, 'must be srt://host:port'),
    srt: SrtSettingsSchema,
  }),
  z.object({
    protocol: z.literal('rtmp'),
    url: z
      .string()
      .trim()
      .max(2048)
      .refine((u) => ['rtmp', 'rtmps'].includes(urlScheme(u)), 'must start with rtmp:// or rtmps://'),
  }),
]);

export const StreamConfigSchema = z.object({
  name: z.string().trim().min(1, 'required').max(100),
  input: InputSchema,
  output: OutputSchema,
});
/** Body of POST /api/streams and PUT /api/streams/:id. */
export type StreamConfigInput = z.input<typeof StreamConfigSchema>;
export type StreamConfig = z.output<typeof StreamConfigSchema>;

export const STREAM_STATES = [
  'stopped',
  'starting',
  'waiting_peer',
  'streaming',
  'stopping',
  'restarting',
  'failed',
  'node_offline',
] as const;
export type StreamState = (typeof STREAM_STATES)[number];

export interface StreamStats {
  packetsOut: number;
  bytesOut: number;
  bitrateKbps: number;
  videoFps: number;
  mediaTimeMs: number;
  uptimeMs: number;
  reconnects: number;
}

export interface StreamStatus {
  state: StreamState;
  message: string;
  restarts: number;
  nodeId: string | null;
  updatedAt: string;
}

/** SRT settings as returned by the API: the passphrase itself is never sent back. */
export interface SrtSettingsView {
  mode: SrtMode;
  hasPassphrase: boolean;
  pbkeylen: 0 | 16 | 24 | 32;
  streamId: string;
  latencyMs: number;
}

export type OutputView =
  | { protocol: 'srt'; url: string; srt: SrtSettingsView }
  | { protocol: 'rtmp'; url: string };

export interface StreamView {
  id: string;
  name: string;
  input: StreamInputSource;
  output: OutputView;
  desiredState: 'running' | 'stopped';
  status: StreamStatus;
  stats: StreamStats | null;
  createdAt: string;
  updatedAt: string;
}

export interface LogEntry {
  time: string;
  level: 'debug' | 'info' | 'warning' | 'error';
  message: string;
}

// ---------------------------------------------------------------------------------------------
// WebSocket /api/events
// ---------------------------------------------------------------------------------------------

export type ServerMessage =
  | { type: 'status'; streamId: string; status: StreamStatus; desiredState: 'running' | 'stopped' }
  | { type: 'stats'; streamId: string; stats: StreamStats }
  | { type: 'log'; streamId: string; entry: LogEntry }
  | { type: 'logs'; streamId: string; entries: LogEntry[] }
  | { type: 'streams_changed' }
  | { type: 'error'; message: string };

export type ClientMessage =
  | { type: 'subscribe_logs'; streamId: string }
  | { type: 'unsubscribe_logs'; streamId: string };

export const ClientMessageSchema = z.discriminatedUnion('type', [
  z.object({ type: z.literal('subscribe_logs'), streamId: z.string().max(64) }),
  z.object({ type: z.literal('unsubscribe_logs'), streamId: z.string().max(64) }),
]);

export interface ApiError {
  error: string;
  issues?: { path: string; message: string }[];
}
