/**
 * 10.4.4 to 10.4.7: host failover after the grace period (FR-09), idle expiry (FR-10), the late
 * joiner's snapshot within 1 s (FR-11), leaving without affecting others (FR-12).
 * Grace and TTL are shortened through the config; the logic is the production logic.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { startServer, teardown, roomWith, track, TestClient, Identity, rest, eventually } from '../helpers.ts';

test('FR-09: a dropped host keeps the seat through the grace period, then the earliest joiner takes over', async () => {
  const grace = 300;
  const server = await startServer({ failoverGraceMs: grace });
  const { room, host, guests } = await roomWith(server, 2, ['First', 'Second']);
  const [first, second] = guests as [TestClient, TestClient];
  host.Send('queue_add', { track: track(1) });
  await first.Saw('state_delta', (p) => p.op === 'queue_add');

  const dropped = Date.now();
  host.Kill();
  const left = await first.Saw('participant_left', (p) => p.participant_id === host.ParticipantId);
  assert.equal(left.payload.reason, 'disconnected');
  assert.ok(!first.Messages.some((m) => m.type === 'host_changed'), 'no handover inside the grace period');

  const changed = await first.Saw('host_changed', () => true, 3000);
  const elapsed = Date.now() - dropped;
  assert.equal(changed.payload.reason, 'failover');
  assert.equal(changed.payload.host_id, first.ParticipantId, 'the earliest joiner');
  assert.equal(changed.payload.previous_host_id, host.ParticipantId);
  assert.ok(elapsed >= grace - 20, `handover waited for the grace period (${elapsed} ms)`);
  assert.ok(elapsed < grace + 2000, `failover within 2 s of the grace period (${elapsed} ms)`);
  await second.Saw('host_changed');

  const granted = await first.Saw('host_granted');
  assert.equal(granted.payload.message, "You're the DJ now");
  assert.equal(granted.payload.reason, 'failover');
  assert.ok(!second.Messages.some((m) => m.type === 'host_granted'));

  // The new host has authority; the old host token is dead.
  assert.equal((await first.Reply(first.Send('playback', { action: 'skip' }))).type, 'ack');
  assert.equal((await rest(server, 'POST', `/v1/rooms/${room.session_id}/skip`, {}, { Authorization: `Bearer ${room.host_token}` })).status, 403);
  assert.equal((await rest(server, 'POST', `/v1/rooms/${room.session_id}/skip`, {}, { Authorization: `Bearer ${granted.payload.host_token}` })).status, 200);
  await teardown(server, [host, ...guests]);
});

test('FR-09: a host that comes back within the grace period keeps the seat', async () => {
  const server = await startServer({ failoverGraceMs: 1500 });
  const { room, host, guests } = await roomWith(server, 1);
  const id = host.Id;
  host.Kill();
  await guests[0]!.Saw('participant_left');
  const back = await TestClient.Join(server, room.session_id, room.join_token, { identity: id, displayName: 'Host' });
  const welcome = back.Messages.find((m) => m.type === 'welcome');
  assert.ok(welcome && welcome.type === 'welcome' && welcome.payload.is_host);
  assert.equal(back.Snapshot().host_id, back.ParticipantId);
  await guests[0]!.Saw('participant_joined', (p) => p.participant.participant_id === back.ParticipantId);
  // Wait past the grace period: still no handover.
  await new Promise((r) => setTimeout(r, 1700));
  assert.ok(!guests[0]!.Messages.some((m) => m.type === 'host_changed'));
  await teardown(server, [host, back, ...guests]);
});

test('FR-09: with nobody left the room is hostless, and the next joiner becomes host', async () => {
  const server = await startServer({ failoverGraceMs: 100 });
  const { room, host } = await roomWith(server, 0);
  host.Kill();
  const later = await TestClient.Join(server, room.session_id, room.join_token, { identity: new Identity() });
  // Joined either before the handover (guest, then promoted) or after (claimed): host either way.
  await later.Saw('host_granted', () => true, 3000);
  await eventually(() => later.Messages.some((m) => m.type === 'host_changed' && m.payload.host_id === later.ParticipantId));
  await teardown(server, [host, later]);
});

test('FR-10: a room idle past the TTL is closed and its link stops working', async () => {
  const server = await startServer({ idleTtlMs: 300, sweepIntervalMs: 50 });
  const { room, host, guests } = await roomWith(server, 1);
  const closed = await host.Saw('room_closed', () => true, 3000);
  assert.equal(closed.payload.reason, 'expired');
  assert.equal((await host.WaitClosed()).code, 4004);
  assert.equal((await guests[0]!.WaitClosed()).code, 4004);
  assert.equal((await rest(server, 'GET', `/v1/join/${room.join_token}`)).status, 404);
  const late = await TestClient.Join(server, room.session_id, room.join_token);
  assert.ok(late.Messages.some((m) => m.type === 'error' && m.payload.code === 'not_found'));
  await teardown(server, [host, ...guests, late]);
});

test('FR-10: activity keeps a room alive past the TTL', async () => {
  const server = await startServer({ idleTtlMs: 400, sweepIntervalMs: 50, chatBucket: [100, 100] });
  const { room, host } = await roomWith(server, 0);
  const until = Date.now() + 900;
  while (Date.now() < until) {
    host.Send('chat', { text: 'still here' });
    await new Promise((r) => setTimeout(r, 100));
  }
  assert.ok(!host.Messages.some((m) => m.type === 'room_closed'));
  assert.equal((await rest(server, 'GET', `/v1/join/${room.join_token}`)).status, 200);
  await teardown(server, [host]);
});

test('FR-11: a late joiner gets the full state within 1 s', async () => {
  const server = await startServer({ queueBucket: [100, 100], frameBucket: [200, 200] });
  const { room, host, guests } = await roomWith(server, 3);
  for (let i = 1; i <= 50; i++) host.Send('queue_add', { track: track(i) });
  host.Send('playback', { action: 'play' });
  host.Send('chat', { text: 'welcome' });
  await guests[0]!.Saw('chat_message');

  const started = Date.now();
  const late = await TestClient.Join(server, room.session_id, room.join_token, { displayName: 'Late' });
  const took = Date.now() - started;
  assert.ok(took < 1000, `snapshot took ${took} ms`);
  const snap = late.Snapshot();
  assert.equal(snap.participants.length, 5);
  assert.equal(snap.host_id, host.ParticipantId);
  assert.equal(snap.now_playing?.item_id, 'q1');
  assert.equal(snap.queue.length, 49);
  assert.equal(snap.playback.status, 'playing');
  assert.equal(snap.recent_chat.at(-1)?.text, 'welcome');
  // A resync after a gap returns the same shape, as a private message.
  late.Send('resync', {});
  await eventually(() => late.Messages.filter((m) => m.type === 'state_snapshot').length === 2);
  await teardown(server, [host, ...guests, late]);
});

test('FR-12: a guest leaving closes only its socket; the room carries on', async () => {
  const server = await startServer();
  const { host, guests } = await roomWith(server, 2);
  const [a, b] = guests as [TestClient, TestClient];
  a.Send('leave', {});
  assert.equal((await a.WaitClosed()).code, 1000);
  const left = await host.Saw('participant_left');
  assert.equal(left.payload.reason, 'left');
  assert.equal(left.payload.participant_id, a.ParticipantId);
  await b.Saw('participant_left');
  assert.equal((await b.Reply(b.Send('chat', { text: 'still here' }))).type, 'ack');
  await host.Saw('chat_message');
  assert.equal(b.Closed, null);
  await teardown(server, [host, ...guests]);
});

test('FR-12: a host leaving hands over at once, with no grace period', async () => {
  const server = await startServer({ failoverGraceMs: 60000 });
  const { host, guests } = await roomWith(server, 2);
  host.Send('leave', {});
  const changed = await guests[1]!.Saw('host_changed', () => true, 1000);
  assert.equal(changed.payload.reason, 'host_left');
  assert.equal(changed.payload.host_id, guests[0]!.ParticipantId);
  await guests[0]!.Saw('host_granted');
  await teardown(server, [host, ...guests]);
});
