import { useMutation, useQuery, useQueryClient } from '@tanstack/react-query';
import { useState } from 'react';
import type { StreamView } from '@openstreamer/shared';
import { api, ApiRequestError } from '../api.ts';
import { LogPanel } from '../components/LogPanel.tsx';
import { StreamDialog } from '../components/StreamDialog.tsx';
import {
  formatBitrate,
  formatDuration,
  inputSummary,
  outputSummary,
  STATE_LABEL,
  STATE_TONE,
} from '../format.ts';

export function StreamsPage() {
  const streams = useQuery({ queryKey: ['streams'], queryFn: api.streams });
  const [editing, setEditing] = useState<StreamView | 'new' | null>(null);
  const [logsFor, setLogsFor] = useState<StreamView | null>(null);

  return (
    <>
      <div className="page-head">
        <div>
          <h1>My streams</h1>
          <p className="muted">Each running stream is an OpenStreamer worker process on a worker node.</p>
        </div>
        <button className="btn primary" onClick={() => setEditing('new')}>
          + Add stream
        </button>
      </div>

      {streams.isLoading && <div className="empty">Loading…</div>}
      {streams.error && <div className="alert error">{(streams.error as Error).message}</div>}
      {streams.data?.length === 0 && (
        <div className="empty card">
          <h3>No streams yet</h3>
          <p className="muted">Add a stream: pick a media file or a live URL as input and an SRT or RTMP destination.</p>
          <button className="btn primary" onClick={() => setEditing('new')}>
            + Add stream
          </button>
        </div>
      )}

      <div className="stream-list">
        {streams.data?.map((s) => (
          <StreamCard key={s.id} stream={s} onEdit={() => setEditing(s)} onLogs={() => setLogsFor(s)} />
        ))}
      </div>

      {editing && <StreamDialog stream={editing === 'new' ? null : editing} onClose={() => setEditing(null)} />}
      {logsFor && <LogPanel stream={logsFor} onClose={() => setLogsFor(null)} />}
    </>
  );
}

function StreamCard({ stream: s, onEdit, onLogs }: { stream: StreamView; onEdit(): void; onLogs(): void }) {
  const qc = useQueryClient();
  const [error, setError] = useState<string | null>(null);
  const replace = (v: StreamView) =>
    qc.setQueryData<StreamView[]>(['streams'], (list) => list?.map((x) => (x.id === v.id ? v : x)));

  const toggle = useMutation({
    mutationFn: () => (s.desiredState === 'running' ? api.stopStream(s.id) : api.startStream(s.id)),
    onMutate: () => setError(null),
    onSuccess: replace,
    onError: (e) => setError(e instanceof ApiRequestError ? e.message : 'request failed'),
  });
  const remove = useMutation({
    mutationFn: () => api.deleteStream(s.id),
    onSuccess: () => qc.setQueryData<StreamView[]>(['streams'], (list) => list?.filter((x) => x.id !== s.id)),
    onError: (e) => setError(e instanceof ApiRequestError ? e.message : 'request failed'),
  });

  const running = s.desiredState === 'running';
  const tone = STATE_TONE[s.status.state];

  return (
    <article className={`card stream tone-${tone}`}>
      <div className="stream-main">
        <div className="stream-title">
          <span className={`badge tone-${tone}`}>
            <span className="dot" />
            {STATE_LABEL[s.status.state]}
          </span>
          <h3>{s.name}</h3>
        </div>
        <dl className="stream-io">
          <dt>Input</dt>
          <dd>
            <span className="kind">{s.input.kind === 'file' ? 'File' : 'URL'}</span>
            <code>{inputSummary(s)}</code>
            {s.input.kind === 'file' && (s.input.realtime || s.input.loop) && (
              <span className="muted small">
                {[s.input.realtime && 'real-time', s.input.loop && 'loop'].filter(Boolean).join(', ')}
              </span>
            )}
          </dd>
          <dt>Output</dt>
          <dd>
            <span className="kind">{s.output.protocol.toUpperCase()}</span>
            <code>{outputSummary(s)}</code>
          </dd>
        </dl>
        {s.status.message && s.status.state !== 'stopped' && (
          <p className={`status-msg ${tone === 'bad' ? 'bad' : ''}`}>{s.status.message}</p>
        )}
        {s.status.state === 'stopped' && s.status.message && <p className="status-msg">{s.status.message}</p>}
        {error && <div className="alert error">{error}</div>}
      </div>

      <div className="stream-side">
        {s.stats && (
          <div className="stats">
            <Stat label="Bitrate" value={formatBitrate(s.stats.bitrateKbps)} />
            <Stat label="Frame rate" value={`${s.stats.videoFps.toFixed(1)} fps`} />
            <Stat label="Uptime" value={formatDuration(s.stats.uptimeMs)} />
            <Stat label="Media time" value={formatDuration(s.stats.mediaTimeMs)} />
          </div>
        )}
        {s.status.restarts > 0 && running && <div className="muted small">Restarts: {s.status.restarts}</div>}
        <div className="actions">
          <button
            className={running ? 'btn danger' : 'btn primary'}
            disabled={toggle.isPending || s.status.state === 'stopping'}
            onClick={() => toggle.mutate()}
          >
            {toggle.isPending ? '…' : running ? 'Stop' : 'Start'}
          </button>
          <button className="btn" onClick={onLogs}>
            Logs
          </button>
          <button className="btn" onClick={onEdit} disabled={running} title={running ? 'Stop the stream to edit it' : ''}>
            Edit
          </button>
          <button
            className="btn ghost"
            disabled={running || remove.isPending}
            title={running ? 'Stop the stream to delete it' : ''}
            onClick={() => {
              if (confirm(`Delete stream "${s.name}"?`)) remove.mutate();
            }}
          >
            Delete
          </button>
        </div>
      </div>
    </article>
  );
}

function Stat({ label, value }: { label: string; value: string }) {
  return (
    <div className="stat">
      <span className="stat-label">{label}</span>
      <span className="stat-value">{value}</span>
    </div>
  );
}
