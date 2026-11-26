/**
 * 10.4.2: anyone adds (FR-04); only the host removes, reorders, skips and pauses (FR-05); the
 * queue holds at most 200 tracks (FR-13). Over WebSocket and REST.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { startServer, rest, teardown, roomWith, track, eventually } from '../helpers.ts';
import { Protocol } from '../../src/protocol/Protocol.ts';

const protocol = new Protocol();

test('FR-04: a guest adds a track and everyone sees it with "added by"', async () => {
  const server = await startServer();
  const { host, guests } = await roomWith(server, 2);
  const [a, b] = guests as [typeof guests[0], typeof guests[0]];
  const seq = a.Send('queue_add', { track: track(1) });
  assert.equal((await a.Reply(seq)).type, 'ack');
  for (const c of [host, a, b]) {
    const d = await c.Saw('state_delta', (p) => p.op === 'queue_add');
    assert.ok(d.payload.op === 'queue_add');
    assert.equal(d.payload.item.added_by, a.ParticipantId);
    assert.equal(d.payload.item.track.title, 'Track 1');
    assert.equal(d.payload.index, 0);
  }
  await teardown(server, [host, ...guests]);
});

test('FR-04 over REST: AddToQueue with a participant token; no token is 401', async () => {
  const server = await startServer();
  const { room, host, guests } = await roomWith(server, 1);
  const g = guests[0]!;
  const r = await rest(server, 'POST', `/v1/rooms/${room.session_id}/queue`, { track: track(2) }, { Authorization: `Bearer ${g.ParticipantToken}` });
  assert.equal(r.status, 201);
  assert.ok(protocol.ValidateRest('AddToQueueResponse', r.body).ok);
  assert.equal(r.body.item.added_by, g.ParticipantId);
  await host.Saw('state_delta', (p) => p.op === 'queue_add');
  const anon = await rest(server, 'POST', `/v1/rooms/${room.session_id}/queue`, { track: track(3) });
  assert.equal(anon.status, 401);
  const bad = await rest(server, 'POST', `/v1/rooms/${room.session_id}/queue`, { track: { ...track(3), video_id: 'nope' } }, { Authorization: `Bearer ${g.ParticipantToken}` });
  assert.equal(bad.status, 400);
  await teardown(server, [host, ...guests]);
});

test('track metadata is cleaned and foreign thumbnails are dropped', async () => {
  const server = await startServer();
  const { host, guests } = await roomWith(server, 1);
  const rlo = String.fromCharCode(0x202e);
  host.Send('queue_add', { track: track(1, { title: `Evil${rlo}gnp.exe`, thumbnail_url: 'https://evil.example/x.png' }) });
  host.Send('queue_add', { track: track(2, { thumbnail_url: 'https://i.ytimg.com/vi/x/hq.jpg' }) });
  const d1 = await guests[0]!.Saw('state_delta', (p) => p.op === 'queue_add' && p.index === 0);
  const d2 = await guests[0]!.Saw('state_delta', (p) => p.op === 'queue_add' && p.index === 1);
  assert.ok(d1.payload.op === 'queue_add' && d2.payload.op === 'queue_add');
  assert.equal(d1.payload.item.track.title, 'Evilgnp.exe');
  assert.equal(d1.payload.item.track.thumbnail_url, undefined);
  assert.equal(d2.payload.item.track.thumbnail_url, 'https://i.ytimg.com/vi/x/hq.jpg');
  await teardown(server, [host, ...guests]);
});

test('FR-05: guests cannot remove, reorder, skip, pause or transfer; the host can', async () => {
  const server = await startServer();
  const { host, guests } = await roomWith(server, 1);
  const g = guests[0]!;
  for (let i = 1; i <= 3; i++) host.Send('queue_add', { track: track(i) });
  await g.Saw('state_delta', (p) => p.op === 'queue_add' && p.index === 2);

  for (const [type, payload] of [
    ['queue_remove', { item_id: 'q1' }],
    ['queue_move', { item_id: 'q1', to_index: 2 }],
    ['playback', { action: 'skip' }],
    ['playback', { action: 'pause' }],
    ['transfer_host', { to_participant_id: g.ParticipantId }],
    ['kick', { participant_id: host.ParticipantId }],
  ] as const) {
    const r = await g.Reply(g.Send(type as 'queue_remove', payload as { item_id: string }));
    assert.ok(r.type === 'error' && r.payload.code === 'forbidden', type);
  }

  assert.equal((await host.Reply(host.Send('queue_move', { item_id: 'q3', to_index: 0 }))).type, 'ack');
  await g.Saw('state_delta', (p) => p.op === 'queue_move' && p.item_id === 'q3' && p.to_index === 0);
  assert.equal((await host.Reply(host.Send('queue_remove', { item_id: 'q1' }))).type, 'ack');
  await g.Saw('state_delta', (p) => p.op === 'queue_remove' && p.item_id === 'q1');
  const missing = await host.Reply(host.Send('queue_remove', { item_id: 'q99' }));
  assert.ok(missing.type === 'error' && missing.payload.code === 'not_found');

  // Skip takes the head (q3 after the move): queue_remove then now_playing, starting after the lead.
  const before = Date.now();
  assert.equal((await host.Reply(host.Send('playback', { action: 'skip' }))).type, 'ack');
  const np = await g.Saw('state_delta', (p) => p.op === 'now_playing');
  assert.ok(np.payload.op === 'now_playing');
  assert.equal(np.payload.now_playing?.item_id, 'q3');
  assert.equal(np.payload.playback.status, 'playing');
  assert.ok(np.payload.playback.at_server_ms >= before + 400, 'start is scheduled with the transition lead');
  const removeIdx = g.Messages.findIndex((m) => m.type === 'state_delta' && m.payload.op === 'queue_remove' && m.payload.item_id === 'q3');
  assert.ok(removeIdx >= 0 && removeIdx < g.Messages.indexOf(np));

  assert.equal((await host.Reply(host.Send('playback', { action: 'pause', pos_ms: 1234 }))).type, 'ack');
  const paused = await g.Saw('state_delta', (p) => p.op === 'playback' && p.playback.status === 'paused');
  assert.ok(paused.payload.op === 'playback' && paused.payload.playback.pos_ms === 1234);
  await teardown(server, [host, ...guests]);
});

test('FR-05: skip with from_item_id is idempotent (no double advance at the end of a track)', async () => {
  const server = await startServer();
  const { host, guests } = await roomWith(server, 1);
  for (let i = 1; i <= 3; i++) host.Send('queue_add', { track: track(i) });
  host.Send('playback', { action: 'play' });
  await guests[0]!.Saw('state_delta', (p) => p.op === 'now_playing' && p.now_playing?.item_id === 'q1');
  const a = host.Send('playback', { action: 'skip', from_item_id: 'q1' });
  const b = host.Send('playback', { action: 'skip', from_item_id: 'q1' });
  await host.Reply(a);
  await host.Reply(b);
  const snapshots = host.Messages.filter((m) => m.type === 'state_snapshot').length;
  host.Send('resync', {});
  const snap = await eventually(() => host.Messages.filter((m) => m.type === 'state_snapshot').length > snapshots && host.Snapshot());
  assert.equal(snap.now_playing?.item_id, 'q2');
  assert.deepEqual(snap.queue.map((q) => q.item_id), ['q3']);
  await teardown(server, [host, ...guests]);
});

test('FR-05 over REST: Skip and TransferHost need the host token', async () => {
  const server = await startServer();
  const { room, host, guests } = await roomWith(server, 1);
  const g = guests[0]!;
  host.Send('queue_add', { track: track(1) });
  await g.Saw('state_delta', (p) => p.op === 'queue_add');
  const asGuest = await rest(server, 'POST', `/v1/rooms/${room.session_id}/skip`, {}, { Authorization: `Bearer ${g.ParticipantToken}` });
  assert.equal(asGuest.status, 403);
  const asHost = await rest(server, 'POST', `/v1/rooms/${room.session_id}/skip`, {}, { Authorization: `Bearer ${room.host_token}` });
  assert.equal(asHost.status, 200);
  assert.ok(protocol.ValidateRest('SkipResponse', asHost.body).ok);
  assert.equal(asHost.body.now_playing.item_id, 'q1');
  await g.Saw('state_delta', (p) => p.op === 'now_playing');

  const transfer = await rest(server, 'POST', `/v1/rooms/${room.session_id}/transfer-host`, { to_participant_id: g.ParticipantId }, { Authorization: `Bearer ${room.host_token}` });
  assert.equal(transfer.status, 200);
  assert.ok(protocol.ValidateRest('TransferHostResponse', transfer.body).ok);
  const changed = await host.Saw('host_changed');
  assert.equal(changed.payload.reason, 'transfer');
  const granted = await g.Saw('host_granted');
  assert.equal(granted.payload.message, "You're the DJ now");
  // The old host token is revoked; the new one works.
  assert.equal((await rest(server, 'POST', `/v1/rooms/${room.session_id}/skip`, {}, { Authorization: `Bearer ${room.host_token}` })).status, 403);
  assert.equal((await rest(server, 'POST', `/v1/rooms/${room.session_id}/skip`, {}, { Authorization: `Bearer ${granted.payload.host_token}` })).status, 200);
  await teardown(server, [host, ...guests]);
});

test('FR-13: the queue holds 200 tracks; the 201st is refused with queue_full', async () => {
  const server = await startServer({ queueBucket: [1000, 1000], frameBucket: [1000, 1000] });
  const { host, guests } = await roomWith(server, 1);
  const g = guests[0]!;
  for (let i = 1; i <= 200; i++) g.Send('queue_add', { track: track(i) });
  await host.Saw('state_delta', (p) => p.op === 'queue_add' && p.index === 199, 10000);
  const over = await g.Reply(g.Send('queue_add', { track: track(201) }));
  assert.ok(over.type === 'error' && over.payload.code === 'queue_full');
  g.Send('resync', {});
  await eventually(() => g.Messages.filter((m) => m.type === 'state_snapshot').length >= 2);
  assert.equal(g.Snapshot().queue.length, 200);
  await teardown(server, [host, ...guests]);
});

test('queue adds are rate limited per participant', async () => {
  const server = await startServer({ queueBucket: [3, 0.001] });
  const { host, guests } = await roomWith(server, 1);
  const g = guests[0]!;
  const replies = [];
  for (let i = 1; i <= 4; i++) replies.push(await g.Reply(g.Send('queue_add', { track: track(i) })));
  assert.deepEqual(replies.map((r) => r.type), ['ack', 'ack', 'ack', 'error']);
  const last = replies[3]!;
  assert.ok(last.type === 'error' && last.payload.code === 'rate_limited' && (last.payload.retry_after_ms ?? 0) > 0);
  await teardown(server, [host, ...guests]);
});
