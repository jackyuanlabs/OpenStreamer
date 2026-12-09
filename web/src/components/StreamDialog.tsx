import { useMutation, useQueryClient } from '@tanstack/react-query';
import { useState, type FormEvent, type ReactNode } from 'react';
import {
  SRT_MODES,
  StreamConfigSchema,
  type SrtMode,
  type StreamConfigInput,
  type StreamView,
} from '@openstreamer/shared';
import { api, ApiRequestError } from '../api.ts';
import { useUser } from '../auth.tsx';

interface FormState {
  name: string;
  inputKind: 'file' | 'url';
  path: string;
  realtime: boolean;
  loop: boolean;
  inputUrl: string;
  protocol: 'srt' | 'rtmp';
  outputUrl: string;
  srtMode: SrtMode;
  passphrase: string;
  removePassphrase: boolean;
  pbkeylen: 0 | 16 | 24 | 32;
  streamId: string;
  latencyMs: string;
}

function initialState(s: StreamView | null): FormState {
  return {
    name: s?.name ?? '',
    inputKind: s?.input.kind ?? 'file',
    path: s?.input.kind === 'file' ? s.input.path : '',
    realtime: s?.input.kind === 'file' ? s.input.realtime : true,
    loop: s?.input.kind === 'file' ? s.input.loop : false,
    inputUrl: s?.input.kind === 'url' ? s.input.url : '',
    protocol: s?.output.protocol ?? 'srt',
    outputUrl: s?.output.url ?? '',
    srtMode: s?.output.protocol === 'srt' ? s.output.srt.mode : 'listener',
    passphrase: '',
    removePassphrase: false,
    pbkeylen: s?.output.protocol === 'srt' ? s.output.srt.pbkeylen : 0,
    streamId: s?.output.protocol === 'srt' ? s.output.srt.streamId : '',
    latencyMs: s?.output.protocol === 'srt' && s.output.srt.latencyMs ? String(s.output.srt.latencyMs) : '',
  };
}

const MODE_HELP: Record<SrtMode, string> = {
  listener: 'OpenStreamer waits for receivers to connect to this port (e.g. srt://0.0.0.0:9000).',
  caller: 'OpenStreamer connects to a receiver that is listening at this address.',
  rendezvous: 'Both sides connect to each other simultaneously (firewall traversal).',
};

export function StreamDialog({ stream, onClose }: { stream: StreamView | null; onClose(): void }) {
  const user = useUser();
  const qc = useQueryClient();
  const [f, setF] = useState<FormState>(() => initialState(stream));
  const [errors, setErrors] = useState<Record<string, string>>({});
  const [formError, setFormError] = useState<string | null>(null);
  const hadPassphrase = stream?.output.protocol === 'srt' && stream.output.srt.hasPassphrase;
  const set = <K extends keyof FormState>(k: K, v: FormState[K]) => setF((prev) => ({ ...prev, [k]: v }));

  function buildPayload(): StreamConfigInput {
    // Passphrase: omitted = keep the stored one, null = remove, string = set a new one.
    let passphrase: string | null | undefined;
    if (f.removePassphrase) passphrase = null;
    else if (f.passphrase) passphrase = f.passphrase;
    else passphrase = stream ? undefined : null;
    return {
      name: f.name,
      input:
        f.inputKind === 'file'
          ? { kind: 'file', path: f.path, realtime: f.realtime, loop: f.loop }
          : { kind: 'url', url: f.inputUrl },
      output:
        f.protocol === 'srt'
          ? {
              protocol: 'srt',
              url: f.outputUrl,
              srt: {
                mode: f.srtMode,
                ...(passphrase !== undefined ? { passphrase } : {}),
                pbkeylen: f.pbkeylen,
                streamId: f.streamId,
                latencyMs: f.latencyMs ? Number(f.latencyMs) : 0,
              },
            }
          : { protocol: 'rtmp', url: f.outputUrl },
    };
  }

  const save = useMutation({
    mutationFn: (payload: StreamConfigInput) =>
      stream ? api.updateStream(stream.id, payload) : api.createStream(payload),
    onSuccess: (saved) => {
      qc.setQueryData<StreamView[]>(['streams'], (list) =>
        stream ? list?.map((x) => (x.id === saved.id ? saved : x)) : [...(list ?? []), saved],
      );
      onClose();
    },
    onError: (e) => {
      if (e instanceof ApiRequestError && e.issues) setErrors(Object.fromEntries(e.issues.map((i) => [i.path, i.message])));
      setFormError(e instanceof ApiRequestError ? e.message : 'request failed');
    },
  });

  function submit(e: FormEvent) {
    e.preventDefault();
    setFormError(null);
    const payload = buildPayload();
    const parsed = StreamConfigSchema.safeParse(payload);
    if (!parsed.success) {
      setErrors(Object.fromEntries(parsed.error.issues.map((i) => [i.path.join('.'), i.message])));
      return;
    }
    setErrors({});
    save.mutate(payload);
  }

  const encrypted = f.protocol === 'srt' && !f.removePassphrase && (f.passphrase !== '' || hadPassphrase);

  return (
    <div className="overlay" onMouseDown={(e) => e.target === e.currentTarget && onClose()}>
      <form className="dialog card" onSubmit={submit} role="dialog" aria-label="Stream configuration">
        <header className="dialog-head">
          <h2>{stream ? 'Edit stream' : 'Add stream'}</h2>
          <button type="button" className="btn ghost icon" onClick={onClose} aria-label="Close">
            ×
          </button>
        </header>

        <Field label="Name" error={errors.name}>
          <input value={f.name} onChange={(e) => set('name', e.target.value)} placeholder="Big Buck Bunny loop" autoFocus />
        </Field>

        <section className="section">
          <h3>Input</h3>
          <Segmented
            value={f.inputKind}
            onChange={(v) => set('inputKind', v)}
            options={[
              ['file', 'Media file'],
              ['url', 'Live source URL'],
            ]}
          />
          {f.inputKind === 'file' ? (
            <>
              <Field label="File path" error={errors['input.path']} hint="Relative to your media folder on the worker node.">
                <div className="prefixed">
                  <span className="prefix">{user.mediaDir}/</span>
                  <input value={f.path} onChange={(e) => set('path', e.target.value)} placeholder="BigBunny_1280x720_5mb.mp4" />
                </div>
              </Field>
              <div className="checks">
                <label>
                  <input type="checkbox" checked={f.realtime} onChange={(e) => set('realtime', e.target.checked)} />
                  Real-time playback <span className="muted">(like ffmpeg -re)</span>
                </label>
                <label>
                  <input type="checkbox" checked={f.loop} onChange={(e) => set('loop', e.target.checked)} />
                  Loop at end of file
                </label>
              </div>
            </>
          ) : (
            <Field label="Source URL" error={errors['input.url']} hint="rtmp://, rtmps://, srt://, udp:// (MPEG-TS), rtp:// or tcp://">
              <input value={f.inputUrl} onChange={(e) => set('inputUrl', e.target.value)} placeholder="udp://239.0.0.1:1234" />
            </Field>
          )}
        </section>

        <section className="section">
          <h3>Output</h3>
          <Segmented
            value={f.protocol}
            onChange={(v) => set('protocol', v)}
            options={[
              ['srt', 'SRT'],
              ['rtmp', 'RTMP'],
            ]}
          />
          <Field
            label={f.protocol === 'srt' ? 'SRT URL' : 'RTMP URL'}
            error={errors['output.url']}
            hint={f.protocol === 'srt' ? 'srt://host:port — options go in the fields below, not in the URL.' : 'rtmp://server/app/stream-key or rtmps://…'}
          >
            <input
              value={f.outputUrl}
              onChange={(e) => set('outputUrl', e.target.value)}
              placeholder={f.protocol === 'srt' ? 'srt://0.0.0.0:9000' : 'rtmp://live.example.com/app/key'}
            />
          </Field>

          {f.protocol === 'srt' && (
            <div className="srt-grid">
              <Field label="Mode" error={errors['output.srt.mode']} hint={MODE_HELP[f.srtMode]}>
                <select value={f.srtMode} onChange={(e) => set('srtMode', e.target.value as SrtMode)}>
                  {SRT_MODES.map((m) => (
                    <option key={m} value={m}>
                      {m[0]!.toUpperCase() + m.slice(1)}
                    </option>
                  ))}
                </select>
              </Field>
              <Field label="Stream ID" error={errors['output.srt.streamId']} hint="Optional; sent to the receiver (max 512 characters).">
                <input value={f.streamId} onChange={(e) => set('streamId', e.target.value)} placeholder="#!::r=live/channel1" />
              </Field>
              <Field label="Passphrase" error={errors['output.srt.passphrase']} hint="10–79 characters. Leave empty for no encryption.">
                <input
                  type="password"
                  autoComplete="new-password"
                  value={f.passphrase}
                  disabled={f.removePassphrase}
                  onChange={(e) => set('passphrase', e.target.value)}
                  placeholder={hadPassphrase ? '•••••••• (unchanged)' : 'none'}
                />
                {hadPassphrase && (
                  <label className="inline-check">
                    <input
                      type="checkbox"
                      checked={f.removePassphrase}
                      onChange={(e) => set('removePassphrase', e.target.checked)}
                    />
                    Remove passphrase
                  </label>
                )}
              </Field>
              <Field label="Key length" error={errors['output.srt.pbkeylen']} hint={encrypted ? 'AES key length for encryption.' : 'Used only with a passphrase.'}>
                <select
                  value={f.pbkeylen}
                  disabled={!encrypted}
                  onChange={(e) => set('pbkeylen', Number(e.target.value) as FormState['pbkeylen'])}
                >
                  <option value={0}>Default (AES-128)</option>
                  <option value={16}>AES-128 (16 bytes)</option>
                  <option value={24}>AES-192 (24 bytes)</option>
                  <option value={32}>AES-256 (32 bytes)</option>
                </select>
              </Field>
              <Field label="Latency (ms)" error={errors['output.srt.latencyMs']} hint="Optional; empty = SRT default (120 ms).">
                <input
                  inputMode="numeric"
                  value={f.latencyMs}
                  onChange={(e) => set('latencyMs', e.target.value.replace(/\D/g, ''))}
                  placeholder="120"
                />
              </Field>
            </div>
          )}
        </section>

        {formError && <div className="alert error">{formError}</div>}
        <footer className="dialog-foot">
          <button type="button" className="btn" onClick={onClose}>
            Cancel
          </button>
          <button className="btn primary" disabled={save.isPending}>
            {save.isPending ? 'Saving…' : stream ? 'Save changes' : 'Add stream'}
          </button>
        </footer>
      </form>
    </div>
  );
}

function Field({ label, error, hint, children }: { label: string; error?: string; hint?: string; children: ReactNode }) {
  return (
    <div className={error ? 'field invalid' : 'field'}>
      <span>{label}</span>
      {children}
      {error ? <small className="error-text">{error}</small> : hint ? <small className="muted">{hint}</small> : null}
    </div>
  );
}

function Segmented<T extends string>({
  value,
  onChange,
  options,
}: {
  value: T;
  onChange(v: T): void;
  options: [T, string][];
}) {
  return (
    <div className="segmented" role="radiogroup">
      {options.map(([v, label]) => (
        <button
          type="button"
          key={v}
          role="radio"
          aria-checked={value === v}
          className={value === v ? 'active' : ''}
          onClick={() => onChange(v)}
        >
          {label}
        </button>
      ))}
    </div>
  );
}
