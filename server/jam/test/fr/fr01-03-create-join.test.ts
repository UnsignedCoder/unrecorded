/**
 * 10.4.1, FR-01 to FR-03: create a room, resolve the share link, join with a signed handshake,
 * see who is there. Plus the handshake's failure modes (10.3.1).
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { startServer, createRoom, rest, TestClient, Identity, teardown, roomWith } from '../helpers.ts';
import { Protocol } from '../../src/protocol/Protocol.ts';

const protocol = new Protocol();

test('FR-01: POST /v1/rooms creates a room with separate 128-bit session id and join token', async () => {
  const server = await startServer();
  const room = await createRoom(server, 'Friday');
  assert.notEqual(room.session_id, room.join_token);
  assert.equal(Buffer.from(room.session_id, 'base64url').length, 16);
  assert.equal(Buffer.from(room.join_token, 'base64url').length, 16);
  assert.equal(Buffer.from(room.host_token, 'base64url').length, 32);
  assert.equal(room.ws_path, `/v1/rooms/${room.session_id}/ws`);
  const second = await createRoom(server);
  assert.notEqual(second.session_id, room.session_id);
  assert.notEqual(second.join_token, room.join_token);
  await teardown(server, []);
});

test('FR-02: the join link resolves to the room; unknown links are 404', async () => {
  const server = await startServer();
  const room = await createRoom(server, 'Friday');
  const r = await rest(server, 'GET', `/v1/join/${room.join_token}`);
  assert.equal(r.status, 200);
  assert.ok(protocol.ValidateRest('ResolveJoinResponse', r.body).ok);
  assert.equal(r.body.session_id, room.session_id);
  assert.equal(r.body.room_name, 'Friday');
  const missing = await rest(server, 'GET', `/v1/join/${'A'.repeat(22)}`);
  assert.equal(missing.status, 404);
  assert.equal(missing.body.error.code, 'not_found');
  // The session id is not a join token.
  assert.equal((await rest(server, 'GET', `/v1/join/${room.session_id}`)).status, 404);
  await teardown(server, []);
});

test('FR-03: the creator claims the host seat; guests join and everyone sees the participants', async () => {
  const server = await startServer();
  const { room, host, guests } = await roomWith(server, 2, ['Ada', 'Grace']);
  const hostWelcome = host.Messages.find((m) => m.type === 'welcome');
  assert.ok(hostWelcome && hostWelcome.type === 'welcome' && hostWelcome.payload.is_host);
  const g1Welcome = guests[0]!.Messages.find((m) => m.type === 'welcome');
  assert.ok(g1Welcome && g1Welcome.type === 'welcome' && !g1Welcome.payload.is_host);

  const snap = guests[1]!.Snapshot();
  assert.equal(snap.session_id, room.session_id);
  assert.equal(snap.host_id, host.ParticipantId);
  assert.deepEqual(snap.participants.map((p) => p.display_name), ['Host', 'Ada', 'Grace']);

  const joined = await host.Saw('participant_joined', (p) => p.participant.display_name === 'Grace');
  assert.equal(joined.payload.participant.participant_id, guests[1]!.ParticipantId);
  // The joiner gets its own presence in the snapshot, not as an event.
  assert.ok(!guests[1]!.Messages.some((m) => m.type === 'participant_joined' && m.payload.participant.participant_id === guests[1]!.ParticipantId));
  await teardown(server, [host, ...guests]);
});

test('the same key gets the same participant id in a room, a different one in another room', async () => {
  const server = await startServer();
  const room = await createRoom(server);
  const other = await createRoom(server);
  const id = new Identity();
  const a = await TestClient.Join(server, room.session_id, room.join_token, { identity: id });
  a.Close();
  await a.WaitClosed();
  const b = await TestClient.Join(server, room.session_id, room.join_token, { identity: id });
  const c = await TestClient.Join(server, other.session_id, other.join_token, { identity: id });
  assert.equal(a.ParticipantId, b.ParticipantId);
  assert.notEqual(b.ParticipantId, c.ParticipantId);
  await teardown(server, [a, b, c]);
});

test('a second connection with the same key replaces the first without presence noise', async () => {
  const server = await startServer();
  const { room, host } = await roomWith(server, 0);
  const id = new Identity();
  const first = await TestClient.Join(server, room.session_id, room.join_token, { identity: id, displayName: 'Phone' });
  const second = await TestClient.Join(server, room.session_id, room.join_token, { identity: id, displayName: 'Phone' });
  assert.equal((await first.WaitClosed()).code, 4005);
  assert.equal(second.Snapshot().participants.length, 2);
  assert.equal(host.Messages.filter((m) => m.type === 'participant_joined').length, 1);
  assert.equal(host.Messages.filter((m) => m.type === 'participant_left').length, 0);
  await teardown(server, [host, first, second]);
});

test('handshake: a wrong join token, a bad signature and a replayed signature are refused', async () => {
  const server = await startServer();
  const room = await createRoom(server);

  const wrongToken = await TestClient.Join(server, room.session_id, 'B'.repeat(22));
  assert.equal((await wrongToken.WaitClosed()).code, 4004);

  const badSig = await TestClient.Join(server, room.session_id, room.join_token, { signature: () => 'A'.repeat(86) });
  assert.equal((await badSig.WaitClosed()).code, 4001);
  assert.ok(badSig.Messages.some((m) => m.type === 'error' && m.payload.code === 'handshake_failed'));

  // A signature made for another connection's nonce doesn't verify on this one.
  const id = new Identity();
  const stale = id.SignHello(room.session_id, 'n'.repeat(43));
  const replay = await TestClient.Join(server, room.session_id, room.join_token, { identity: id, signature: () => stale });
  assert.equal((await replay.WaitClosed()).code, 4001);

  // A signature for another room doesn't verify here.
  const other = await createRoom(server);
  const crossRoom = await TestClient.Join(server, room.session_id, room.join_token, { identity: id, signature: (nonce) => id.SignHello(other.session_id, nonce) });
  assert.equal((await crossRoom.WaitClosed()).code, 4001);
  await teardown(server, [wrongToken, badSig, replay, crossRoom]);
});

test('handshake: silence past the timeout, a non-hello first frame and an unknown protocol version close the socket', async () => {
  const server = await startServer({ handshakeTimeoutMs: 200 });
  const room = await createRoom(server);
  const silent = await TestClient.Join(server, room.session_id, room.join_token, { bNoHello: true });
  assert.equal((await silent.WaitClosed()).code, 4000);

  const rude = await TestClient.Join(server, room.session_id, room.join_token, { bNoHello: true });
  rude.Send('chat', { text: 'hi' });
  assert.equal((await rude.WaitClosed()).code, 4001);

  const future = await TestClient.Join(server, room.session_id, room.join_token, { protocolVersion: 2 });
  assert.equal((await future.WaitClosed()).code, 4001);
  assert.ok(future.Messages.some((m) => m.type === 'error' && m.payload.code === 'unsupported_protocol'));
  await teardown(server, [silent, rude, future]);
});

test('host token: a wrong one is refused, and a claimed seat cannot be taken by another key', async () => {
  const server = await startServer();
  const { room, host } = await roomWith(server, 0);
  const wrong = await TestClient.Join(server, room.session_id, room.join_token, { hostToken: 'x'.repeat(43) });
  assert.equal((await wrong.WaitClosed()).code, 4001);
  const thief = await TestClient.Join(server, room.session_id, room.join_token, { hostToken: room.host_token });
  assert.equal((await thief.WaitClosed()).code, 4001);
  assert.ok(thief.Messages.some((m) => m.type === 'error' && m.payload.code === 'forbidden'));
  await teardown(server, [host, wrong, thief]);
});

test('room capacity: the 51st participant is refused', async () => {
  const server = await startServer({ participantsMax: 3 });
  const { room, host, guests } = await roomWith(server, 2);
  const extra = await TestClient.Join(server, room.session_id, room.join_token);
  assert.ok(extra.Messages.some((m) => m.type === 'error' && m.payload.code === 'room_full'));
  await extra.WaitClosed();
  await teardown(server, [host, ...guests, extra]);
});
