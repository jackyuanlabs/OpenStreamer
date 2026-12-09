import type { StreamState, StreamView } from '@openstreamer/shared';

export const STATE_LABEL: Record<StreamState, string> = {
  stopped: 'Stopped',
  starting: 'Starting',
  waiting_peer: 'Waiting for peer',
  streaming: 'Streaming',
  stopping: 'Stopping',
  restarting: 'Restarting',
  failed: 'Failed',
  node_offline: 'Node offline',
};

export type Tone = 'neutral' | 'busy' | 'good' | 'warn' | 'bad';

export const STATE_TONE: Record<StreamState, Tone> = {
  stopped: 'neutral',
  starting: 'busy',
  waiting_peer: 'warn',
  streaming: 'good',
  stopping: 'busy',
  restarting: 'warn',
  failed: 'bad',
  node_offline: 'bad',
};

export function formatDuration(ms: number): string {
  const s = Math.floor(ms / 1000);
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const sec = s % 60;
  return h > 0 ? `${h}:${String(m).padStart(2, '0')}:${String(sec).padStart(2, '0')}` : `${m}:${String(sec).padStart(2, '0')}`;
}

export function formatBitrate(kbps: number): string {
  return kbps >= 1000 ? `${(kbps / 1000).toFixed(2)} Mbit/s` : `${Math.round(kbps)} kbit/s`;
}

export function inputSummary(s: StreamView): string {
  return s.input.kind === 'file' ? s.input.path : s.input.url;
}

const SRT_MODE_LABEL = { caller: 'caller', listener: 'listener', rendezvous: 'rendezvous' } as const;

export function outputSummary(s: StreamView): string {
  if (s.output.protocol === 'rtmp') return s.output.url;
  const parts = [s.output.url, SRT_MODE_LABEL[s.output.srt.mode]];
  if (s.output.srt.hasPassphrase) parts.push(s.output.srt.pbkeylen ? `AES-${s.output.srt.pbkeylen * 8}` : 'encrypted');
  if (s.output.srt.streamId) parts.push(`id ${s.output.srt.streamId}`);
  return parts.join(' · ');
}
