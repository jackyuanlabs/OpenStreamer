import { describe, expect, it } from 'vitest';
import { StreamConfigSchema } from '@openstreamer/shared';

const base = {
  name: 'x',
  input: { kind: 'file', path: 'a.mp4' },
  output: { protocol: 'srt', url: 'srt://127.0.0.1:9000', srt: {} },
};

const parse = (patch: Record<string, unknown>) => StreamConfigSchema.safeParse({ ...base, ...patch });

describe('stream config validation', () => {
  it('accepts a minimal SRT stream and applies defaults', () => {
    const r = StreamConfigSchema.parse(base);
    expect(r.input).toEqual({ kind: 'file', path: 'a.mp4', loop: false, realtime: true });
    expect(r.output.protocol === 'srt' && r.output.srt).toEqual({ mode: 'caller', pbkeylen: 0, streamId: '', latencyMs: 0 });
  });

  it.each(['../b.mp4', 'a/../../b.mp4', 'C:\\Windows\\win.ini', '/etc/passwd', '\\\\server\\share\\x'])(
    'rejects file path %s',
    (path) => expect(parse({ input: { kind: 'file', path } }).success).toBe(false),
  );

  it.each(['file:///etc/passwd', 'concat:a|b', 'http://169.254.169.254/', 'D:\\Media\\a.mp4'])(
    'rejects input URL %s',
    (url) => expect(parse({ input: { kind: 'url', url } }).success).toBe(false),
  );

  it('accepts live input URLs', () => {
    expect(parse({ input: { kind: 'url', url: 'rtmp://localhost/live/key' } }).success).toBe(true);
    expect(parse({ input: { kind: 'url', url: 'udp://239.0.0.1:1234' } }).success).toBe(true);
  });

  it('validates SRT settings', () => {
    const srt = (s: object, url = 'srt://127.0.0.1:9000') => parse({ output: { protocol: 'srt', url, srt: s } }).success;
    expect(srt({ passphrase: 'short' })).toBe(false);
    expect(srt({ passphrase: 'x'.repeat(80) })).toBe(false);
    expect(srt({ passphrase: 'long-enough-1' })).toBe(true);
    expect(srt({ pbkeylen: 20 })).toBe(false);
    expect(srt({ pbkeylen: 24 })).toBe(true);
    expect(srt({ mode: 'listener' })).toBe(true);
    expect(srt({ mode: 'server' })).toBe(false);
    expect(srt({ streamId: 'x'.repeat(513) })).toBe(false);
    expect(srt({}, 'srt://127.0.0.1:9000?mode=listener')).toBe(false);
    expect(srt({}, 'srt://127.0.0.1')).toBe(false);
    expect(srt({}, 'rtmp://127.0.0.1:9000')).toBe(false);
  });

  it('validates RTMP output', () => {
    expect(parse({ output: { protocol: 'rtmp', url: 'rtmps://a.example/app/key' } }).success).toBe(true);
    expect(parse({ output: { protocol: 'rtmp', url: 'srt://a:1' } }).success).toBe(false);
  });
});
