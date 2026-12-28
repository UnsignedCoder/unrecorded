/**
 * ADR-0239: a queue_add or chat re-sent with the same cmd_id is applied once (FR-04, FR-08), and a
 * failover whose grace timer was lost still happens (FR-09).
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { startServer, teardown, roomWith, track, SPLIT } from '../helpers.ts';

test('a queue_add re-sent with the same cmd_id is acked again and added once', async () => {
  const server = await startServer();
  const { host, guests } = await roomWith(server, 2);
  const [a, b] = guests as [typeof guests[0], typeof guests[0]];
  const first = a.Send('queue_add', { track: track(1), cmd_id: 'add-0001-aaaa' });
  assert.equal((await a.Reply(first)).type, 'ack');
  const again = a.Send('queue_add', { track: track(1), cmd_id: 'add-0001-aaaa' });
  assert.equal((await a.Reply(again)).type, 'ack', 'the re-send is acked, so the client stops');
  // Another participant may use the same id: ids are per participant.
  assert.equal((await b.Reply(b.Send('queue_add', { track: track(2), cmd_id: 'add-0001-aaaa' }))).type, 'ack');
  // A different id is a new command.
  assert.equal((await a.Reply(a.Send('queue_add', { track: track(1), cmd_id: 'add-0002-aaaa' }))).type, 'ack');
  await host.Saw('state_delta', (p) => p.op === 'queue_add' && p.index === 2);
  host.Send('resync', {}); // answered with a snapshot, not an ack
  const snap = await host.Saw('state_snapshot', (p) => p.room.queue.length >= 3);
  assert.deepEqual(snap.payload.room.queue.map((q) => q.track.title), ['Track 1', 'Track 2', 'Track 1']);
  await teardown(server, [host, ...guests]);
});

test('a chat re-sent with the same cmd_id is posted once', async () => {
  const server = await startServer();
  const { host, guests } = await roomWith(server, 1);
  const g = guests[0]!;
  assert.equal((await g.Reply(g.Send('chat', { text: 'hello', cmd_id: 'chat-0001-xyz' }))).type, 'ack');
  assert.equal((await g.Reply(g.Send('chat', { text: 'hello', cmd_id: 'chat-0001-xyz' }))).type, 'ack');
  assert.equal((await g.Reply(g.Send('chat', { text: 'second', cmd_id: 'chat-0002-xyz' }))).type, 'ack');
  await host.Saw('chat_message', (p) => p.message.text === 'second');
  assert.equal(host.Messages.filter((m) => m.type === 'chat_message' && m.payload.message.text === 'hello').length, 1);
  // A malformed id is a bad request, not silently ignored.
  const bad = await g.Reply(g.Send('chat', { text: 'x', cmd_id: 'no' }));
  assert.ok(bad.type === 'error' && bad.payload.code === 'bad_request');
  await teardown(server, [host, ...guests]);
});

test('FR-09: a failover whose grace timer was lost happens on the room\'s next access', { skip: SPLIT ? 'reaches into the in-process orchestrator' : false }, async () => {
  const server = await startServer({ failoverGraceMs: 100 });
  const { host, guests } = await roomWith(server, 1);
  const g = guests[0]!;
  // The timer write is lost (the orchestrator that made it died before Redis had it).
  const timers = (server.orchestrator as unknown as { Timers: { Schedule: (...a: unknown[]) => void } }).Timers;
  timers.Schedule = () => undefined;
  host.Kill();
  await g.Saw('participant_left', (p) => p.participant_id === host.ParticipantId);
  await new Promise((r) => setTimeout(r, 100 + 2000 + 100)); // grace + catch-up slack
  assert.equal(g.Messages.some((m) => m.type === 'host_granted'), false, 'nothing fired by itself');
  assert.equal((await g.Reply(g.Send('chat', { text: 'anyone?' }))).type, 'ack');
  const changed = await g.Saw('host_changed', (p) => p.reason === 'failover');
  assert.equal(changed.payload.host_id, g.ParticipantId);
  await g.Saw('host_granted');
  await teardown(server, [g]);
});
