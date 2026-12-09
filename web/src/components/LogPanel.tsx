import { useEffect, useRef } from 'react';
import type { StreamView } from '@openstreamer/shared';
import { useStreamLogs } from '../events.ts';

export function LogPanel({ stream, onClose }: { stream: StreamView; onClose(): void }) {
  const entries = useStreamLogs(stream.id);
  const bottom = useRef<HTMLDivElement>(null);

  useEffect(() => {
    bottom.current?.scrollIntoView({ block: 'end' });
  }, [entries.length]);

  return (
    <div className="overlay drawer-overlay" onMouseDown={(e) => e.target === e.currentTarget && onClose()}>
      <aside className="drawer" aria-label={`Logs of ${stream.name}`}>
        <header className="dialog-head">
          <h2>Logs · {stream.name}</h2>
          <button className="btn ghost icon" onClick={onClose} aria-label="Close">
            ×
          </button>
        </header>
        <div className="logs">
          {entries.length === 0 && <p className="muted">No log lines yet. Lines appear here while the stream runs.</p>}
          {entries.map((e, i) => (
            <div key={i} className={`log log-${e.level}`}>
              <time>{new Date(e.time).toLocaleTimeString()}</time>
              <span className="lvl">{e.level}</span>
              <span className="msg">{e.message}</span>
            </div>
          ))}
          <div ref={bottom} />
        </div>
      </aside>
    </div>
  );
}
