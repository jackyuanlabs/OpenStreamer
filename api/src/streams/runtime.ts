import type { LogEntry, StreamState, StreamStats } from '@openstreamer/shared';

export interface Runtime {
  state: StreamState;
  message: string;
  restarts: number;
  nodeId: string | null;
  updatedAt: number;
  stats: StreamStats | null;
}

const MAX_LOG_LINES = 300;

/** In-memory actual state of streams as last reported by their nodes, plus recent log lines. */
export class RuntimeStore {
  readonly #runtime = new Map<string, Runtime>();
  readonly #logs = new Map<string, LogEntry[]>();

  get(id: string): Runtime | undefined {
    return this.#runtime.get(id);
  }

  set(id: string, value: Omit<Runtime, 'updatedAt' | 'stats'> & { stats?: StreamStats | null }): Runtime {
    const prev = this.#runtime.get(id);
    const next: Runtime = {
      ...value,
      updatedAt: Date.now(),
      // Keep stats while streaming; clear them once the stream is no longer active.
      stats: value.stats !== undefined ? value.stats : isActive(value.state) ? (prev?.stats ?? null) : null,
    };
    this.#runtime.set(id, next);
    return next;
  }

  setStats(id: string, stats: StreamStats): void {
    const rt = this.#runtime.get(id);
    if (rt) rt.stats = stats;
  }

  entries(): IterableIterator<[string, Runtime]> {
    return this.#runtime.entries();
  }

  delete(id: string): void {
    this.#runtime.delete(id);
    this.#logs.delete(id);
  }

  appendLog(id: string, entry: LogEntry): void {
    let list = this.#logs.get(id);
    if (!list) this.#logs.set(id, (list = []));
    list.push(entry);
    if (list.length > MAX_LOG_LINES) list.splice(0, list.length - MAX_LOG_LINES);
  }

  logs(id: string): LogEntry[] {
    return [...(this.#logs.get(id) ?? [])];
  }
}

export function isActive(state: StreamState): boolean {
  return ['starting', 'waiting_peer', 'streaming', 'stopping', 'restarting'].includes(state);
}
