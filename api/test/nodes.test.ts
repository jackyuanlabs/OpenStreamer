// API Service <-> Manager protocol with a fake manager speaking real gRPC.
import { afterAll, beforeAll, describe, expect, it } from 'vitest';
import { Client, FakeManager, startApp, waitUntil, type TestEnv } from './helpers.ts';

const PASSWORD = 'correct horse battery';

describe('node gateway', () => {
  let env: TestEnv;
  let alice: Client;

  beforeAll(async () => {
    env = await startApp();
    await env.service.users.create({ username: 'alice', password: PASSWORD, role: 'user', maxStreams: 5 });
    alice = await Client.login(env, 'alice', PASSWORD);
  });
  afterAll(async () => env.close());

  it('rejects managers with an unknown token or a token for another node', async () => {
    const bad = new FakeManager(env.gatewayPort, { token: 'wrong-token-wrong-token' });
    await waitUntil(() => bad.status);
    expect(bad.status!.code).toBe(16); // UNAUTHENTICATED
    bad.close();

    const other = new FakeManager(env.gatewayPort, { nodeId: 'node-2' });
    await waitUntil(() => other.status);
    expect(other.status!.code).toBe(7); // PERMISSION_DENIED
    other.close();
  });

  it('fails to start when no node is online', async () => {
    const s = await alice.request('POST', '/api/streams', {
      name: 'offline',
      input: { kind: 'file', path: 'a.mp4' },
      output: { protocol: 'rtmp', url: 'rtmp://example.com/live/key' },
    });
    const res = await alice.request('POST', `/api/streams/${s.body.id}/start`);
    expect(res.status).toBe(503);
  });

  it('runs the full stream lifecycle through a manager', async () => {
    const manager = new FakeManager(env.gatewayPort);
    const reconcile = await manager.waitForCommand('reconcile');
    expect(reconcile.reconcile.desired).toEqual([]);

    const created = await alice.request('POST', '/api/streams', {
      name: 'bunny',
      input: { kind: 'file', path: 'shows/BigBunny.mp4' },
      output: {
        protocol: 'srt',
        url: 'srt://127.0.0.1:9000',
        srt: { mode: 'listener', passphrase: 'passphrase-1234', pbkeylen: 32, streamId: 'bunny', latencyMs: 200 },
      },
    });
    expect(created.status).toBe(201);
    const id = created.body.id;

    const started = await alice.request('POST', `/api/streams/${id}/start`);
    expect(started.status).toBe(200);
    expect(started.body.desiredState).toBe('running');

    const start = await manager.waitForCommand('start');
    expect(start.start.config).toMatchObject({
      streamId: id,
      input: { kind: 'KIND_FILE', path: 'shows/BigBunny.mp4', mediaScope: 'alice', realtime: true },
      output: {
        protocol: 'PROTOCOL_SRT',
        url: 'srt://127.0.0.1:9000',
        srt: { mode: 'MODE_LISTENER', passphrase: 'passphrase-1234', pbkeylen: 32, streamid: 'bunny', latencyMs: 200 },
      },
    });

    manager.status_(id, 'STREAM_STATE_WAITING_PEER', 'waiting for an SRT caller');
    manager.status_(id, 'STREAM_STATE_STREAMING', 'streaming');
    manager.send({
      stats: {
        streamId: id,
        stats: { packetsOut: 100, bytesOut: 125000, bitrateKbps: 1000, videoFps: 24, mediaTimeMs: 4000, uptimeMs: 4000, reconnects: 0 },
      },
    });
    const v = await waitUntil(async () => {
      const r = await alice.request('GET', `/api/streams/${id}`);
      return r.body.stats ? r.body : null;
    });
    expect(v.status.state).toBe('streaming');
    expect(v.stats.bitrateKbps).toBe(1000);

    // Node disconnects: stream shows node_offline but stays desired.
    manager.close();
    await waitUntil(async () => (await alice.request('GET', `/api/streams/${id}`)).body.status.state === 'node_offline');

    // Node comes back: the API asks it to run the stream again.
    const again = new FakeManager(env.gatewayPort);
    const rec = await again.waitForCommand('reconcile');
    expect(rec.reconcile.desired.map((c: any) => c.streamId)).toEqual([id]);

    // Worker gives up -> stream becomes stopped with the error kept.
    again.status_(id, 'STREAM_STATE_FAILED', 'giving up after 5 restarts');
    await waitUntil(async () => {
      const r = await alice.request('GET', `/api/streams/${id}`);
      return r.body.desiredState === 'stopped' && r.body.status.state === 'failed';
    });

    // Start again, then stop -> stop command.
    await alice.request('POST', `/api/streams/${id}/start`);
    again.status_(id, 'STREAM_STATE_STREAMING', 'streaming');
    const stopped = await alice.request('POST', `/api/streams/${id}/stop`);
    expect(stopped.body.desiredState).toBe('stopped');
    const stop = await again.waitForCommand('stop');
    expect(stop.stop.streamId).toBe(id);
    again.status_(id, 'STREAM_STATE_STOPPED', 'stopped on request');
    await waitUntil(async () => (await alice.request('GET', `/api/streams/${id}`)).body.status.state === 'stopped');
    again.close();
  });

  it('rejects a second manager using a node id that is already connected', async () => {
    const first = new FakeManager(env.gatewayPort);
    await first.waitForCommand('reconcile');

    // Another manager process (different instance) with the same node id and token.
    const second = new FakeManager(env.gatewayPort);
    await waitUntil(() => second.status);
    expect(second.status!.code).toBe(6); // ALREADY_EXISTS
    expect(second.status!.details).toContain("node id 'node-1' is already connected");
    second.close();

    // The established manager is untouched and still the node.
    await new Promise((r) => setTimeout(r, 400));
    expect(first.status).toBeNull();
    expect((await alice.request('GET', '/api/health')).body.nodes).toBe(1);

    // The same instance reconnecting (e.g. after a network blip) replaces its old connection.
    const reconnect = new FakeManager(env.gatewayPort, { instanceId: first.instanceId });
    await reconnect.waitForCommand('reconcile');
    await waitUntil(() => first.status);
    expect((await alice.request('GET', '/api/health')).body.nodes).toBe(1);
    first.close();
    reconnect.close();
    await waitUntil(async () => (await alice.request('GET', '/api/health')).body.nodes === 0);
  });

  it('marks a silent node offline after the heartbeat TTL', async () => {
    const m = new FakeManager(env.gatewayPort, { heartbeats: false });
    await m.waitForCommand('reconcile');
    expect((await alice.request('GET', '/api/health')).body.nodes).toBe(1);
    await waitUntil(async () => (await alice.request('GET', '/api/health')).body.nodes === 0, 4000);
    m.close();
  });
});
