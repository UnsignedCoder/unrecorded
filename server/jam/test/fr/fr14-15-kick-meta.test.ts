/**
 * 10.4.8 and 10.4.9: kick with no rejoin (FR-14), GET /meta (FR-15).
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { startServer, teardown, roomWith, TestClient, Identity, rest } from '../helpers.ts';
import { Protocol } from '../../src/protocol/Protocol.ts';

const protocol = new Protocol();

test('FR-14: a kicked participant is removed and cannot rejoin with the same key', async () => {
  const server = await startServer();
  const { room, host, guests } = await roomWith(server, 2);
  const [target, other] = guests as [TestClient, TestClient];
  assert.equal((await host.Reply(host.Send('kick', { participant_id: target.ParticipantId }))).type, 'ack');
  assert.equal((await target.WaitClosed()).code, 4003);
  assert.ok(target.Messages.some((m) => m.type === 'error' && m.payload.code === 'denied'));
  const left = await other.Saw('participant_left', (p) => p.participant_id === target.ParticipantId);
  assert.equal(left.payload.reason, 'kicked');

  const again = await TestClient.Join(server, room.session_id, room.join_token, { identity: target.Id });
  assert.equal((await again.WaitClosed()).code, 4003);
  assert.ok(again.Messages.some((m) => m.type === 'error' && m.payload.code === 'denied'));
  assert.ok(!again.Messages.some((m) => m.type === 'welcome'));
  assert.ok(!other.Messages.some((m) => m.type === 'participant_joined'));
  await teardown(server, [host, ...guests, again]);
});

test('FR-14: rotating the join link locks out new keys too; members stay', async () => {
  const server = await startServer();
  const { room, host, guests } = await roomWith(server, 1);
  host.Send('rotate_join_token', {});
  const rotated = await host.Saw('join_token_rotated');
  const fresh = rotated.payload.join_token;
  assert.notEqual(fresh, room.join_token);
  assert.equal((await rest(server, 'GET', `/v1/join/${room.join_token}`)).status, 404);
  assert.equal((await rest(server, 'GET', `/v1/join/${fresh}`)).status, 200);
  const stranger = await TestClient.Join(server, room.session_id, room.join_token, { identity: new Identity() });
  assert.equal((await stranger.WaitClosed()).code, 4004);
  const invited = await TestClient.Join(server, room.session_id, fresh);
  assert.ok(invited.Messages.some((m) => m.type === 'welcome'));
  assert.equal(guests[0]!.Closed, null);
  await teardown(server, [host, ...guests, stranger, invited]);
});

test('FR-14: the host cannot kick itself and a guest cannot kick anyone', async () => {
  const server = await startServer();
  const { host, guests } = await roomWith(server, 1);
  const self = await host.Reply(host.Send('kick', { participant_id: host.ParticipantId }));
  assert.ok(self.type === 'error' && self.payload.code === 'bad_request');
  const guest = await guests[0]!.Reply(guests[0]!.Send('kick', { participant_id: host.ParticipantId }));
  assert.ok(guest.type === 'error' && guest.payload.code === 'forbidden');
  await teardown(server, [host, ...guests]);
});

test('FR-15: GET /meta describes the server, its protocol and its limits', async () => {
  const server = await startServer();
  const r = await rest(server, 'GET', '/meta');
  assert.equal(r.status, 200);
  const v = protocol.ValidateRest('MetaResponse', r.body);
  assert.ok(v.ok, v.ok ? '' : v.error);
  assert.equal(r.body.service, 'unrecorded-jam');
  assert.deepEqual(r.body.protocol_versions, [1]);
  assert.equal(r.body.limits.queue_max, 200);
  assert.equal(r.body.limits.chat_backfill, 50);
  assert.equal(r.body.limits.reaction_burst, 10);
  assert.equal(r.body.limits.reaction_per_sec, 3);
  assert.equal(r.body.limits.chat_burst, 5);
  assert.equal(r.body.limits.chat_per_sec, 1);
  assert.equal(r.body.reactions.length, 12);
  assert.ok(Math.abs(r.body.server_time_ms - Date.now()) < 1000);
  assert.equal(r.headers.get('access-control-allow-origin'), null, 'no CORS');
  assert.equal(r.headers.get('cache-control'), 'no-store');
  assert.equal((await rest(server, 'POST', '/meta', {})).status, 400);
  await teardown(server, []);
});
