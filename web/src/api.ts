import type {
  ApiError,
  CreateUserInput,
  LogEntry,
  MeResponse,
  StreamConfigInput,
  StreamView,
  UpdateUserInput,
  UserView,
} from '@openstreamer/shared';

export class ApiRequestError extends Error {
  readonly status: number;
  readonly issues: ApiError['issues'];

  constructor(status: number, body: ApiError | null) {
    super(body?.error ?? `request failed (${status})`);
    this.status = status;
    this.issues = body?.issues;
  }
}

let csrfToken = '';
let onUnauthorized: () => void = () => undefined;

export function setCsrfToken(token: string): void {
  csrfToken = token;
}

export function setUnauthorizedHandler(fn: () => void): void {
  onUnauthorized = fn;
}

async function request<T>(method: string, url: string, body?: unknown): Promise<T> {
  const headers: Record<string, string> = {};
  if (body !== undefined) headers['content-type'] = 'application/json';
  if (method !== 'GET' && csrfToken) headers['x-csrf-token'] = csrfToken;
  const res = await fetch(url, {
    method,
    headers,
    credentials: 'same-origin',
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  const text = await res.text();
  const json = text ? JSON.parse(text) : null;
  if (!res.ok) {
    if (res.status === 401 && url !== '/api/auth/login') onUnauthorized();
    throw new ApiRequestError(res.status, json);
  }
  return json as T;
}

export const api = {
  me: () => request<MeResponse>('GET', '/api/auth/me'),
  login: (username: string, password: string) =>
    request<MeResponse>('POST', '/api/auth/login', { username, password }),
  logout: () => request<{ ok: boolean }>('POST', '/api/auth/logout'),

  streams: () => request<StreamView[]>('GET', '/api/streams'),
  createStream: (input: StreamConfigInput) => request<StreamView>('POST', '/api/streams', input),
  updateStream: (id: string, input: StreamConfigInput) => request<StreamView>('PUT', `/api/streams/${id}`, input),
  deleteStream: (id: string) => request<void>('DELETE', `/api/streams/${id}`),
  startStream: (id: string) => request<StreamView>('POST', `/api/streams/${id}/start`),
  stopStream: (id: string) => request<StreamView>('POST', `/api/streams/${id}/stop`),
  streamLogs: (id: string) => request<LogEntry[]>('GET', `/api/streams/${id}/logs`),

  users: () => request<UserView[]>('GET', '/api/admin/users'),
  createUser: (input: CreateUserInput) => request<UserView>('POST', '/api/admin/users', input),
  updateUser: (id: string, input: UpdateUserInput) => request<UserView>('PATCH', `/api/admin/users/${id}`, input),
};
