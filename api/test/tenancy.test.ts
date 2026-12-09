// Each user must only ever see and control their own stream configurations and streams.
import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import { Client, FakeManager, startApp, waitUntil, type TestEnv } from './helpers.ts';

const PASSWORD = 'correct horse battery';
const PASSPHRASE = 'super-secret-passphrase';

const srtStream = (name: string, port = 9000) => ({
  name,
  input: { kind: 'file', path: 'BigBunny_1280x720_5mb.mp4' },
  output: {
    protocol: 'srt',
    url: `srt://0.0.0.0:${port}`,
    srt: { mode: 'listener', passphrase: PASSPHRASE, pbkeylen: 32, streamId: 'cam1' },
  },
});

describe('tenant isolation', () => {
  let env: TestEnv;
  let alice: Client;
  let bob: Client;
  let manager: FakeManager;
  let aliceStreamId: string;

  beforeAll(async () => {
    env = await startApp();
    await env.service.users.create({ username: 'alice', password: PASSWORD, role: 'user', maxStreams: 5 });
    await env.service.users.create({ username: 'bob', password: PASSWORD, role: 'admin', maxStreams: 5 });
    alice = await Client.login(env, 'alice', PASSWORD);
    bob = await Client.login(env, 'bob', PASSWORD);
    manager = new FakeManager(env.gatewayPort);
    await manager.waitForCommand('reconcile');

    const res = await alice.request('POST', '/api/streams', srtStream('alice cam'));
    expect(res.status).toBe(201);
    aliceStreamId = res.body.id;
  });

  afterAll(async () => {
    manager.close();
    await env.close();
  });

  it('lists only the caller’s streams', async () => {
    const a = await alice.request('GET', '/api/streams');
    expect(a.body.map((s: any) => s.id)).toEqual([aliceStreamId]);
    const b = await bob.request('GET', '/api/streams');
    expect(b.body).toEqual([]); // even an administrator only sees their own
  });

  it('answers 404 for every operation on another user’s stream', async () => {
    const base = `/api/streams/${aliceStreamId}`;
    for (const [method, url, body] of [
      ['GET', base],
      ['PUT', base, srtStream('hijack')],
      ['DELETE', base],
      ['POST', `${base}/start`],
      ['POST', `${base}/stop`],
      ['GET', `${base}/logs`],
    ] as const) {
      const res = await bob.request(method, url, body);
      expect(res.status, `${method} ${url}`).toBe(404);
    }
    const still = await alice.request('GET', base);
    expect(still.status).toBe(200);
    expect(still.body.name).toBe('alice cam');
    expect(still.body.desiredState).toBe('stopped');
  });

  it('never returns the SRT passphrase', async () => {
    const res = await alice.request('GET', `/api/streams/${aliceStreamId}`);
    expect(res.body.output.srt.hasPassphrase).toBe(true);
    expect(res.text).not.toContain(PASSPHRASE);
    expect((await alice.request('GET', '/api/streams')).text).not.toContain(PASSPHRASE);
  });

  it('requires authentication and a CSRF token', async () => {
    const anon = new Client(env);
    expect((await anon.request('GET', '/api/streams')).status).toBe(401);
    expect((await anon.request('POST', '/api/streams', srtStream('x'))).status).toBe(401);
    expect((await alice.request('POST', '/api/streams', srtStream('x'), { csrf: false })).status).toBe(403);
    await expect(anon.connectEvents()).rejects.toThrow(/401/);
  });

  it('delivers real-time events only to the owner', async () => {
    const aliceEvents = await alice.connectEvents();
    const bobEvents = await bob.connectEvents();

    const started = await alice.request('POST', `/api/streams/${aliceStreamId}/start`);
    expect(started.status).toBe(200);
    await manager.waitForCommand('start');
    manager.status_(aliceStreamId, 'STREAM_STATE_STREAMING', 'streaming to srt://0.0.0.0:9000');
    manager.send({ log: { streamId: aliceStreamId, level: 'LOG_LEVEL_INFO', message: 'hello alice', unixMs: Date.now() } });

    await aliceEvents.waitFor((m) => m.type === 'status' && m.status.state === 'streaming');

    // Bob cannot subscribe to Alice's logs either.
    bobEvents.send({ type: 'subscribe_logs', streamId: aliceStreamId });
    await bobEvents.waitFor((m) => m.type === 'error');

    aliceEvents.send({ type: 'subscribe_logs', streamId: aliceStreamId });
    const backlog = await aliceEvents.waitFor((m) => m.type === 'logs');
    expect(backlog.type === 'logs' && backlog.entries.some((e) => e.message === 'hello alice')).toBe(true);

    await new Promise((r) => setTimeout(r, 200));
    expect(bobEvents.messages.filter((m) => 'streamId' in m && m.streamId === aliceStreamId)).toEqual([]);
    aliceEvents.close();
    bobEvents.close();
  });

  it('rejects a listener port already used by another user without revealing them', async () => {
    const created = await bob.request('POST', '/api/streams', srtStream('bob cam', 9000));
    expect(created.status).toBe(201);
    const res = await bob.request('POST', `/api/streams/${created.body.id}/start`);
    expect(res.status).toBe(409);
    expect(res.body.error).toMatch(/port 9000 is already in use/);
    expect(res.text).not.toMatch(/alice/);

    const other = await bob.request('PUT', `/api/streams/${created.body.id}`, srtStream('bob cam', 9001));
    expect(other.status).toBe(200);
    expect((await bob.request('POST', `/api/streams/${created.body.id}/start`)).status).toBe(200);
  });

  it('enforces per-user stream quotas', async () => {
    await env.service.users.create({ username: 'carol', password: PASSWORD, role: 'user', maxStreams: 1 });
    const carol = await Client.login(env, 'carol', PASSWORD);
    expect((await carol.request('POST', '/api/streams', srtStream('one', 9010))).status).toBe(201);
    const second = await carol.request('POST', '/api/streams', srtStream('two', 9011));
    expect(second.status).toBe(409);
  });

  it('only administrators manage users', async () => {
    expect((await alice.request('GET', '/api/admin/users')).status).toBe(403);
    const list = await bob.request('GET', '/api/admin/users');
    expect(list.status).toBe(200);
    expect(list.body.every((u: any) => !('password_hash' in u) && !('passwordHash' in u))).toBe(true);
  });

  it('disabling a user ends their sessions and stops their streams', async () => {
    const bobAdmin = bob;
    const users = (await bobAdmin.request('GET', '/api/admin/users')).body as any[];
    const aliceUser = users.find((u) => u.username === 'alice');
    const before = manager.commands.length;
    const res = await bobAdmin.request('PATCH', `/api/admin/users/${aliceUser.id}`, { disabled: true });
    expect(res.status).toBe(200);
    expect((await alice.request('GET', '/api/streams')).status).toBe(401);
    await waitUntil(() => manager.commands.slice(before).find((c) => 'stop' in c && c.stop.streamId === aliceStreamId));
  });
});
