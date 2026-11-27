/**
 * 10.3 and the M10 (server) mini pass: each test reproduces a known attack on WebSocket/REST
 * servers against a real instance (findings M10-01 and up in docs/security/findings.json).
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { connect } from 'node:net';
import WebSocket from 'ws';
import { startServer, teardown, roomWith, createRoom, rest, TestClient, eventually, track, SPLIT } from './helpers.ts';

/** Edge-socket tests the split run's in-test proxy would distort (the edge code is the same in every role). */
const EDGE_ONLY = { skip: SPLIT ? 'single-process only: the test proxy sits in front of the edge' : false };

/** Sends a raw HTTP request and returns the status line. */
function rawRequest(port: number, text: string, timeoutMs = 3000): Promise<string> {
  return new Promise((resolve, reject) => {
    const s = connect(port, '127.0.0.1', () => s.write(text));
    let buf = '';
    s.on('data', (d) => (buf += d.toString()));
    s.on('close', () => resolve(buf.split('\r\n')[0] ?? ''));
    s.on('error', reject);
    setTimeout(() => {
      s.destroy();
      resolve(buf.split('\r\n')[0] ?? '');
    }, timeoutMs).unref();
  });
}

test('M10-01 CSWSH: a browser page on another origin cannot open a socket; allowlisted origins can', async () => {
  const server = await startServer({ allowedOrigins: ['https://app.unrecorded.example'] });
  const room = await createRoom(server);
  await assert.rejects(TestClient.Join(server, room.session_id, room.join_token, { origin: 'https://evil.example' }), /upgrade refused: 403/);
  await assert.rejects(TestClient.Join(server, room.session_id, room.join_token, { origin: 'null' }), /upgrade refused: 403/);
  const ok = await TestClient.Join(server, room.session_id, room.join_token, { origin: 'https://app.unrecorded.example' });
  assert.ok(ok.Messages.some((m) => m.type === 'welcome'));
  // Native clients send no Origin and pass.
  const native = await TestClient.Join(server, room.session_id, room.join_token);
  assert.ok(native.Messages.some((m) => m.type === 'welcome'));
  await teardown(server, [ok, native]);
});

test('M10-01 CSRF: REST calls with a foreign Origin are refused and no CORS headers are ever sent', async () => {
  const server = await startServer();
  const r = await rest(server, 'POST', '/v1/rooms', {}, { Origin: 'https://evil.example' });
  assert.equal(r.status, 403);
  assert.equal(r.body.error.code, 'origin_denied');
  const pre = await rest(server, 'OPTIONS', '/v1/rooms', undefined, { Origin: 'https://evil.example', 'Access-Control-Request-Method': 'POST' });
  assert.equal(pre.headers.get('access-control-allow-origin'), null);
  // A form post (text/plain) is not accepted as JSON.
  const form = await rest(server, 'POST', '/v1/rooms', '{"room_name":"x"}', { 'Content-Type': 'text/plain' });
  assert.equal(form.status, 400);
  await teardown(server, []);
});

test('M10-02 auth bypass: commands before hello, a second hello, and host commands from guests all fail', async () => {
  const server = await startServer();
  const { room, host, guests } = await roomWith(server, 1);
  const g = guests[0]!;
  const again = await g.Reply(g.Send('hello', { protocol: 1, join_token: room.join_token, public_key: host.Id.PublicKey, signature: 'A'.repeat(86), display_name: 'x', host_token: room.host_token }));
  assert.ok(again.type === 'error' && again.payload.code === 'bad_request');
  assert.equal(g.Snapshot().host_id, host.ParticipantId);
  const pre = await TestClient.Join(server, room.session_id, room.join_token, { bNoHello: true });
  pre.Send('queue_add', { track: track(1) });
  assert.equal((await pre.WaitClosed()).code, 4001);
  // A bearer for room A is useless in room B.
  const other = await createRoom(server);
  const cross = await rest(server, 'POST', `/v1/rooms/${other.session_id}/skip`, {}, { Authorization: `Bearer ${room.host_token}` });
  assert.equal(cross.status, 403);
  await teardown(server, [host, ...guests, pre]);
});

test('M10-03 room enumeration: session ids alone do not let you in, and unknown rooms look the same as wrong tokens', async () => {
  const server = await startServer();
  const room = await createRoom(server);
  const wrong = await TestClient.Join(server, room.session_id, 'C'.repeat(22));
  const missing = await TestClient.Join(server, 'D'.repeat(22), room.join_token);
  const [w, m] = [wrong.Messages.find((x) => x.type === 'error'), missing.Messages.find((x) => x.type === 'error')];
  assert.ok(w && m && w.type === 'error' && m.type === 'error');
  assert.equal(w.payload.code, m.payload.code);
  assert.equal(w.payload.message, m.payload.message);
  await teardown(server, [wrong, missing]);
});

test('M10-05 compression bombs: permessage-deflate is never negotiated', async () => {
  const server = await startServer();
  const room = await createRoom(server);
  const ws = new WebSocket(`ws://127.0.0.1:${server.port}/v1/rooms/${room.session_id}/ws`, { perMessageDeflate: true });
  const ext = await new Promise<string | undefined>((resolve, reject) => {
    ws.once('upgrade', (res) => resolve(res.headers['sec-websocket-extensions'] as string | undefined));
    ws.once('error', reject);
  });
  assert.equal(ext, undefined);
  ws.terminate();
  await teardown(server, []);
});

test('M10-06 oversized frames close the socket (1009); oversized REST bodies are 413', async () => {
  const server = await startServer();
  const { room, host } = await roomWith(server, 0);
  host.SendRaw(JSON.stringify({ type: 'chat', seq: 1, ts: 0, payload: { text: 'x'.repeat(20000) } }));
  assert.equal((await host.WaitClosed()).code, 1009);
  const big = await rest(server, 'POST', `/v1/rooms/${room.session_id}/queue`, { track: track(1), pad: 'x'.repeat(20000) }, { Authorization: `Bearer ${room.host_token}` });
  assert.equal(big.status, 413);
  await teardown(server, [host]);
});

test('M10-07 message floods: past the per-socket frame budget the socket is closed (4008)', async () => {
  const server = await startServer({ frameBucket: [20, 10] });
  const { host, guests } = await roomWith(server, 1);
  for (let i = 0; i < 40; i++) guests[0]!.Send('ping', { ping_id: i, client_ts: 1 });
  assert.equal((await guests[0]!.WaitClosed()).code, 4008);
  assert.equal(host.Closed, null, 'the rest of the room is unaffected');
  await teardown(server, [host, ...guests]);
});

test('M10-08 prototype pollution: __proto__ and constructor keys are rejected, Object.prototype is untouched', async () => {
  const server = await startServer();
  const { room, host } = await roomWith(server, 0);
  host.SendRaw('{"type":"chat","seq":5,"ts":0,"payload":{"text":"hi","__proto__":{"isAdmin":true}}}');
  const e1 = await host.Reply(5);
  assert.ok(e1.type === 'error' && e1.payload.code === 'bad_request');
  host.SendRaw('{"type":"queue_add","seq":6,"ts":0,"payload":{"track":{"video_id":"dQw4w9WgXcQ","title":"t","artist":"a","duration_ms":1,"constructor":{"prototype":{"x":1}}}}}');
  const e2 = await host.Reply(6);
  assert.equal(e2.type, 'error');
  const r = await rest(server, 'POST', '/v1/rooms', '{"__proto__":{"polluted":1}}');
  assert.equal(r.status, 400);
  assert.equal(({} as Record<string, unknown>)['isAdmin'], undefined);
  assert.equal(({} as Record<string, unknown>)['polluted'], undefined);
  assert.equal(host.Closed, null, 'a bad command is an error, not a disconnect');
  void room;
  await teardown(server, [host]);
});

test('M10-09 malformed frames: binary frames close (4002); invalid JSON after the handshake is an error', async () => {
  const server = await startServer();
  const { host, guests } = await roomWith(server, 1);
  host.SendRaw('{not json');
  await host.Saw('error', (p) => p.code === 'bad_request');
  guests[0]!.SendRaw(Buffer.from([1, 2, 3]));
  assert.equal((await guests[0]!.WaitClosed()).code, 4002);
  await teardown(server, [host, ...guests]);
});

test('M10-10 slowloris: a request whose headers never finish is cut off', EDGE_ONLY, async () => {
  // Production: 10 s for headers, 15 s per request. Shortened here; the mechanism is Node's.
  const server = await startServer({ headersTimeoutMs: 300, requestTimeoutMs: 500 });
  let started = Date.now();
  const headers = await rawRequest(server.port, 'GET /meta HTTP/1.1\r\nHost: x\r\nX-Slow: ', 5000);
  assert.ok(Date.now() - started < 4000, 'unfinished headers are cut off');
  assert.ok(headers === '' || /^HTTP\/1\.1 (408|400)/.test(headers), headers);
  started = Date.now();
  const body = await rawRequest(server.port, 'POST /v1/rooms HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\nContent-Length: 100\r\n\r\n{', 5000);
  assert.ok(Date.now() - started < 4000, 'a body that never ends is cut off');
  assert.ok(body === '' || /^HTTP\/1\.1 (408|400)/.test(body), body);
  await teardown(server, []);
});

test('M10-11 oversized headers are refused (431)', async () => {
  const server = await startServer();
  const status = await rawRequest(server.port, `GET /meta HTTP/1.1\r\nHost: x\r\nX-Big: ${'a'.repeat(10000)}\r\n\r\n`);
  assert.match(status, /^HTTP\/1\.1 431/);
  await teardown(server, []);
});

test('M10-12 connection floods: one address is capped', EDGE_ONLY, async () => {
  const server = await startServer({ maxConnectionsPerIp: 3, restBucket: [100, 100] });
  const room = await createRoom(server);
  const clients = [];
  for (let i = 0; i < 3; i++) clients.push(await TestClient.Join(server, room.session_id, room.join_token));
  await assert.rejects(TestClient.Join(server, room.session_id, room.join_token), /upgrade refused: 429/);
  await teardown(server, clients);
});

test('M10-13 room-creation spam is rate limited per address', async () => {
  const server = await startServer({ createRoomBucket: [2, 0.001] });
  assert.equal((await rest(server, 'POST', '/v1/rooms', {})).status, 201);
  assert.equal((await rest(server, 'POST', '/v1/rooms', {})).status, 201);
  const third = await rest(server, 'POST', '/v1/rooms', {});
  assert.equal(third.status, 429);
  assert.ok(Number(third.headers.get('retry-after')) > 0);
  await teardown(server, []);
});

test('M10-14 identity spoofing: display names lose bidi and control tricks; avatars only from YouTube image hosts', async () => {
  const server = await startServer();
  const room = await createRoom(server);
  const rlo = String.fromCharCode(0x202e);
  const zwsp = String.fromCharCode(0x200b);
  const a = await TestClient.Join(server, room.session_id, room.join_token, { displayName: `Ho${zwsp}st${rlo}`, avatarUrl: 'https://yt3.ggpht.com/a=s88', channelId: 'UC' + 'a'.repeat(22) });
  const b = await TestClient.Join(server, room.session_id, room.join_token, { displayName: 'Bob', avatarUrl: 'https://ggpht.com.evil.example/a.png', channelId: 'not-a-channel' });
  const c = await TestClient.Join(server, room.session_id, room.join_token, { displayName: 'Cy', avatarUrl: 'https://user:pw@i.ytimg.com/x.jpg' });
  const d = await TestClient.Join(server, room.session_id, room.join_token, { displayName: 'Di', avatarUrl: 'javascript:alert(1)' });
  const ps = d.Snapshot().participants;
  const by = (n: string) => ps.find((p) => p.display_name === n);
  assert.ok(by('Host'), 'zero-width and bidi characters stripped');
  assert.equal(by('Host')?.avatar_url, 'https://yt3.ggpht.com/a=s88');
  assert.equal(by('Host')?.channel_id, 'UC' + 'a'.repeat(22));
  assert.equal(by('Bob')?.avatar_url, undefined);
  assert.equal(by('Bob')?.channel_id, undefined);
  assert.equal(by('Cy')?.avatar_url, undefined);
  assert.equal(by('Di')?.avatar_url, undefined);
  const blank = await TestClient.Join(server, room.session_id, room.join_token, { displayName: `${rlo}${zwsp} ` });
  assert.equal((await blank.WaitClosed()).code, 4001);
  await teardown(server, [a, b, c, d, blank]);
});

test('M10-15 slow readers: a socket that stops reading is dropped before it eats memory', EDGE_ONLY, async () => {
  const server = await startServer({ maxBufferedBytes: 64 * 1024, chatBucket: [100000, 100000], frameBucket: [100000, 100000] });
  const { room, host, guests } = await roomWith(server, 1);
  // The guest's TCP socket stops reading; the host keeps the room busy.
  (guests[0]!.Ws as unknown as { _socket: { pause(): void } })._socket.pause();
  const text = 'y'.repeat(450);
  let sent = 0;
  await eventually(() => {
    for (let i = 0; i < 50; i++) host.Send('chat', { text });
    sent += 50;
    return server.gateway.ConnectionCount() === 1 || sent > 20000;
  }, 20000, 'slow reader dropped');
  assert.equal(server.gateway.ConnectionCount(), 1);
  void room;
  await teardown(server, [host, ...guests]);
});
