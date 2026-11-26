/**
 * 10.4.3: playback changes and host pulses fan out (FR-06), reactions are aggregated and rate
 * limited (FR-07), chat fans out with a 50-message backfill on join (FR-08). Also 10.5 pong.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { startServer, teardown, roomWith, track, TestClient, eventually } from '../helpers.ts';

test('FR-06: play, seek and pause reach every guest; playhead pulses reach guests but not the host', async () => {
  const server = await startServer();
  const { host, guests } = await roomWith(server, 2);
  host.Send('queue_add', { track: track(1) });
  host.Send('playback', { action: 'play' });
  for (const g of guests) await g.Saw('state_delta', (p) => p.op === 'now_playing' && p.now_playing?.item_id === 'q1');

  host.Send('playback', { action: 'seek', pos_ms: 60000 });
  for (const g of guests) await g.Saw('state_delta', (p) => p.op === 'playback' && p.playback.pos_ms === 60000 && p.playback.status === 'playing');

  const now = Date.now();
  host.Send('playhead', { item_id: 'q1', pos_ms: 61000, sampled_at_server_ms: now, playing: true });
  for (const g of guests) {
    const ph = await g.Saw('playhead');
    assert.equal(ph.payload.pos_ms, 61000);
    assert.equal(ph.payload.sampled_at_server_ms, now);
    assert.ok(ph.payload.server_received_ms >= now - 1000);
  }
  // A stale pulse (item no longer current) is dropped; a guest pulse is refused.
  host.Send('playhead', { item_id: 'q9', pos_ms: 1, sampled_at_server_ms: now, playing: true });
  const r = await guests[0]!.Reply(guests[0]!.Send('playhead', { item_id: 'q1', pos_ms: 1, sampled_at_server_ms: now, playing: true }));
  assert.ok(r.type === 'error' && r.payload.code === 'forbidden');

  host.Send('playback', { action: 'pause', pos_ms: 62000 });
  for (const g of guests) await g.Saw('state_delta', (p) => p.op === 'playback' && p.playback.status === 'paused' && p.playback.pos_ms === 62000);
  assert.ok(!host.Messages.some((m) => m.type === 'playhead'), 'the host never gets its own pulse back');
  assert.equal(guests[1]!.Messages.filter((m) => m.type === 'playhead').length, 1, 'the stale pulse was dropped');
  await teardown(server, [host, ...guests]);
});

test('FR-07: reactions from several guests arrive as one aggregated burst', async () => {
  const server = await startServer({ reactionWindowMs: 150 });
  const { host, guests } = await roomWith(server, 2);
  const fire = String.fromCodePoint(0x1f525);
  const clap = String.fromCodePoint(0x1f44f);
  guests[0]!.Send('reaction', { emoji: fire as '🔥' });
  guests[0]!.Send('reaction', { emoji: fire as '🔥' });
  guests[1]!.Send('reaction', { emoji: fire as '🔥' });
  guests[1]!.Send('reaction', { emoji: clap as '👏' });
  const burst = await host.Saw('reaction_burst');
  const byEmoji = new Map(burst.payload.reactions.map((r) => [r.emoji as string, r]));
  assert.equal(byEmoji.get(fire)?.count, 3);
  assert.deepEqual(new Set(byEmoji.get(fire)?.from), new Set([guests[0]!.ParticipantId, guests[1]!.ParticipantId]));
  assert.equal(byEmoji.get(clap)?.count, 1);
  assert.equal(host.Messages.filter((m) => m.type === 'reaction_burst').length, 1);
  await teardown(server, [host, ...guests]);
});

test('FR-07: reactions are limited to a burst of 10, then about 3 per second', async () => {
  const server = await startServer({ frameBucket: [100, 100] });
  const { host, guests } = await roomWith(server, 1);
  const g = guests[0]!;
  for (let i = 0; i < 11; i++) g.Send('reaction', { emoji: '👍' });
  const err = await g.Saw('error', (p) => p.code === 'rate_limited');
  assert.ok((err.payload.retry_after_ms ?? 0) > 0 && (err.payload.retry_after_ms ?? 0) <= 400);
  const burst = await host.Saw('reaction_burst');
  assert.equal(burst.payload.reactions[0]!.count, 10);
  await teardown(server, [host, ...guests]);
});

test('FR-08: chat reaches everyone, is cleaned, and is limited to 5 then 1 per second', async () => {
  const server = await startServer({ frameBucket: [100, 100] });
  const { host, guests } = await roomWith(server, 1, ['Ada']);
  const g = guests[0]!;
  const bell = String.fromCharCode(7);
  const rlo = String.fromCharCode(0x202e);
  const seq = g.Send('chat', { text: `  hi${bell} there${rlo}  ` });
  assert.equal((await g.Reply(seq)).type, 'ack');
  const msg = await host.Saw('chat_message');
  assert.equal(msg.payload.message.text, 'hi there');
  assert.equal(msg.payload.message.display_name, 'Ada');
  assert.equal(msg.payload.message.participant_id, g.ParticipantId);
  await g.Saw('chat_message'); // the sender gets it too

  const replies = [];
  for (let i = 0; i < 5; i++) replies.push(g.Send('chat', { text: `m${i}` }));
  const results = await Promise.all(replies.map((s) => g.Reply(s)));
  assert.deepEqual(results.map((r) => r.type), ['ack', 'ack', 'ack', 'ack', 'error']);
  const empty = await host.Reply(host.Send('chat', { text: String.fromCharCode(0x200b) }));
  assert.ok(empty.type === 'error' && empty.payload.code === 'bad_request');
  await teardown(server, [host, ...guests]);
});

test('FR-08: a late joiner gets the last 50 messages, oldest first', async () => {
  const server = await startServer({ chatBucket: [100, 100], frameBucket: [100, 100] });
  const { room, host } = await roomWith(server, 0);
  for (let i = 1; i <= 55; i++) host.Send('chat', { text: `line ${i}` });
  await host.Saw('chat_message', (p) => p.message.text === 'line 55');
  const late = await TestClient.Join(server, room.session_id, room.join_token);
  const chat = late.Snapshot().recent_chat;
  assert.equal(chat.length, 50);
  assert.equal(chat[0]!.text, 'line 6');
  assert.equal(chat[49]!.text, 'line 55');
  await teardown(server, [host, late]);
});

test('10.5: pong echoes the ping and reports protocol, wall and monotonic server time', async () => {
  const server = await startServer();
  const { host } = await roomWith(server, 0);
  const t0 = performance.now();
  host.Send('ping', { ping_id: 1, client_ts: t0 });
  const p1 = await host.Saw('pong', (p) => p.ping_id === 1);
  host.Send('ping', { ping_id: 2, client_ts: performance.now() });
  const p2 = await host.Saw('pong', (p) => p.ping_id === 2);
  assert.equal(p1.payload.client_ts, t0);
  assert.ok(Math.abs(p1.payload.server_time_ms - Date.now()) < 1000, 'protocol clock is epoch-anchored');
  assert.ok(Math.abs(p1.payload.server_wall_ms - Date.now()) < 1000);
  assert.ok(p2.payload.server_time_ms >= p1.payload.server_time_ms, 'protocol clock is monotonic');
  assert.ok(p2.payload.server_mono_ms >= p1.payload.server_mono_ms);
  // The minimum-RTT estimate the client will use (JAM_CLIENT_SYNC.md) lands near zero on loopback.
  const rtt = performance.now() - t0;
  const offset = p1.payload.server_time_ms - (performance.now() - rtt / 2 + performance.timeOrigin);
  assert.ok(Math.abs(offset) < 1000);
  await teardown(server, [host]);
});

test('10.5: pings are rate limited separately from commands', async () => {
  const server = await startServer({ pingBucket: [3, 0.001], frameBucket: [100, 100] });
  const { host } = await roomWith(server, 0);
  for (let i = 0; i < 4; i++) host.Send('ping', { ping_id: i, client_ts: 1 });
  await eventually(() => host.Messages.filter((m) => m.type === 'pong').length === 3 && host.Messages.some((m) => m.type === 'error' && m.payload.code === 'rate_limited'));
  await teardown(server, [host]);
});
