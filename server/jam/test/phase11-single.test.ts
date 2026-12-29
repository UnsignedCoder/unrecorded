/**
 * Phase 11 features in the single process: the drift-report endpoint (11.6.4), the metrics
 * listener (11.6.1), the flags (11.7.1), end-of-room summaries (11.3) and draining (11.5).
 * Real server, real sockets, as in the FR tests.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { request } from 'node:http';
import { startServer, roomWith, rest, track, TestClient, teardown, createRoom, eventually, SPLIT } from './helpers.ts';

const SINGLE = { skip: SPLIT ? 'single-process internals' : false };

function getMetrics(port: number): Promise<string> {
  return new Promise((resolve, reject) => {
    request({ host: '127.0.0.1', port, path: '/metrics', agent: false }, (res) => {
      const chunks: Buffer[] = [];
      res.on('data', (c: Buffer) => chunks.push(c));
      res.on('end', () => resolve(Buffer.concat(chunks).toString('utf8')));
    }).on('error', reject).end();
  });
}

test('11.6.4: guests report drift over REST; only current-track samples count; validated, authenticated, rate limited', async () => {
  const server = await startServer();
  const { room, host, guests } = await roomWith(server, 1);
  host.Send('queue_add', { track: track(1) });
  host.Send('playback', { action: 'play' });
  const np = await guests[0]!.Saw('state_delta', (p) => p.op === 'now_playing');
  const item = np.payload.op === 'now_playing' ? np.payload.now_playing!.item_id : 'q0';
  const path = `/v1/rooms/${room.session_id}/drift`;
  const auth = { Authorization: `Bearer ${guests[0]!.ParticipantToken}` };
  const body = { samples: [{ item_id: item, drift_ms: -42, applied_skew_ms: 12, sampled_at_server_ms: Date.now() }, { item_id: 'q999', drift_ms: 5, sampled_at_server_ms: Date.now() }] };
  const ok = await rest(server, 'POST', path, body, auth);
  assert.equal(ok.status, 202);
  assert.deepEqual(ok.body, { accepted: 1 });
  assert.equal((await rest(server, 'POST', path, body)).status, 401);
  assert.equal((await rest(server, 'POST', path, { samples: [{ item_id: item, drift_ms: 1, sampled_at_server_ms: 1, extra: 1 }] }, auth)).status, 400);
  assert.equal((await rest(server, 'POST', path, { samples: [] }, auth)).status, 400);
  assert.equal((await rest(server, 'POST', path, { samples: [{ item_id: item, drift_ms: 9999999, sampled_at_server_ms: 1 }] }, auth)).status, 400);
  const statuses: number[] = [];
  for (let i = 0; i < 4; i++) statuses.push((await rest(server, 'POST', path, body, auth)).status);
  assert.ok(statuses.includes(429), `rate limited: ${statuses.join(',')}`);
  if (!SPLIT) {
    const text = await server.metrics.Text();
    // Three accepted requests with one current-track sample each; the stale sample never counts.
    const accepted = statuses.filter((s) => s === 202).length + 1;
    // Seconds (Prometheus base units): |-42 ms| lands in the 0.05 s bucket, |12 ms| in 0.02 s (the old ms buckets read 50 and 20).
    assert.match(text.body, new RegExp(`jam_playhead_drift_seconds_count\\{role="single"\\} ${accepted}\\n`));
    assert.match(text.body, new RegExp(`jam_transition_skew_seconds_count\\{role="single"\\} ${accepted}\\n`));
    assert.match(text.body, new RegExp(`jam_playhead_drift_seconds_bucket\\{le="0.03",role="single"\\} 0\\n`));
    assert.match(text.body, new RegExp(`jam_playhead_drift_seconds_bucket\\{le="0.05",role="single"\\} ${accepted}\\n`));
    assert.match(text.body, new RegExp(`jam_transition_skew_seconds_bucket\\{le="0.02",role="single"\\} ${accepted}\\n`));
    assert.ok(!/jam_playhead_drift_ms|jam_transition_skew_ms/.test(text.body), 'the old ms names are gone');
  }
  await teardown(server, [host, ...guests]);
});

test('11.6.1: the metrics listener serves Prometheus text on its own port, labels are closed sets', SINGLE, async () => {
  const server = await startServer({ metricsPort: 0 });
  const { host, guests } = await roomWith(server, 1);
  host.Send('chat', { text: 'hi' });
  await guests[0]!.Saw('chat_message');
  const text = await getMetrics(server.metricsPort);
  for (const name of ['jam_ws_connections', 'jam_snapshot_seconds_bucket', 'jam_fanout_seconds_bucket', 'jam_commands_total', 'jam_command_seconds_bucket', 'jam_rooms_created_total', 'jam_failover_seconds_bucket']) {
    assert.ok(text.includes(name), `exports ${name}`);
  }
  assert.match(text, /jam_commands_total\{type="chat",result="ok",role="single"\} 1/);
  assert.ok(!text.includes(host.ParticipantId) && !text.includes('Guest'), 'no ids or names in labels');
  // The public edge does not serve metrics.
  assert.equal((await rest(server, 'GET', '/metrics')).status, 404);
  await teardown(server, [host, ...guests]);
});

test('11.7.1: switched-off flags refuse CreateRoom (503) and new handshakes (4001), running rooms carry on', SINGLE, async () => {
  const server = await startServer();
  const { room, host } = await roomWith(server, 0);
  server.flags.SetLocal('jam_region_enabled', false);
  const r = await rest(server, 'POST', '/v1/rooms', {});
  assert.equal(r.status, 503);
  assert.equal(r.body.error.code, 'rate_limited');
  assert.ok(r.headers.get('retry-after'));
  const guest = await TestClient.Join(server, room.session_id, room.join_token);
  assert.equal((await guest.WaitClosed()).code, 4001);
  assert.equal((await host.Reply(host.Send('chat', { text: 'still on' }))).type, 'ack');
  server.flags.SetLocal('jam_region_enabled', true);
  await createRoom(server);
  await teardown(server, [host, guest]);
});

test('11.3: an expired room hands its summary to the sink: counts and video ids only', SINGLE, async () => {
  const server = await startServer({ idleTtlMs: 400, sweepIntervalMs: 50, reactionBucket: [50, 50] });
  const { room, host, guests } = await roomWith(server, 2);
  host.Send('queue_add', { track: track(1) });
  host.Send('playback', { action: 'play' });
  guests[0]!.Send('reaction', { emoji: '🔥' });
  guests[1]!.Send('reaction', { emoji: '🔥' });
  host.Send('chat', { text: 'secret words' });
  await guests[0]!.Saw('chat_message');
  await host.Saw('room_closed', () => true, 3000);
  const s = await eventually(() => server.summaries.Items.find((x) => x.sessionId === room.session_id), 2000, 'summary');
  assert.equal(s.closeReason, 'expired');
  assert.equal(s.peakParticipants, 3);
  assert.equal(s.distinctParticipants, 3);
  assert.equal(s.queueAdds, 1);
  assert.equal(s.chatMessages, 1);
  assert.deepEqual(s.plays.map((p) => p.videoId), [track(1).video_id]);
  assert.equal(s.reactions.reduce((n, r) => n + r.count, 0), 2);
  const json = JSON.stringify(s);
  assert.ok(!json.includes('secret words') && !json.includes('Guest') && !json.includes(host.Id.PublicKey), 'no chat, names or keys');
  await teardown(server, [host, ...guests]);
});

test('11.5: draining refuses new sockets (503), reports unhealthy, and closes open ones with 1001', SINGLE, async () => {
  const server = await startServer();
  const { room, host, guests } = await roomWith(server, 1);
  const drained = server.gateway.Drain(200);
  assert.equal((await rest(server, 'GET', '/healthz')).status, 503);
  await assert.rejects(TestClient.Join(server, room.session_id, room.join_token), /503/);
  await drained;
  assert.equal((await host.WaitClosed()).code, 1001);
  assert.equal((await guests[0]!.WaitClosed()).code, 1001);
  await teardown(server, [host, ...guests]);
});
