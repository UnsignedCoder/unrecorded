/**
 * Own-code exploit review 2026-11-28 (docs/SECURITY.md, "Own-code exploit review 2026-11-28:
 * Connect and Jam server"): the attacks that hit comparable software, replayed against the Connect
 * socket with real clients. Each test names the attack it reproduces. Raw frames (no ws client)
 * where a well-behaved client library would refuse to send what an attacker sends.
 */
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { connect as netConnect, type Socket } from 'node:net';
import { randomBytes } from 'node:crypto';
import WebSocket from 'ws';
import { startServer, eventually } from '../helpers.ts';
import { ConnectSocket, Device, Joiner, cc, pairCode } from './helpers.ts';
import { randomPairCode } from '../../src/util/crypto.ts';
import type { JamServer } from '../../src/server.ts';

async function done(server: JamServer, sockets: Array<ConnectSocket | null>): Promise<void> {
  for (const s of sockets) s?.Kill();
  await server.close();
  for (const s of sockets) s?.AssertClean();
  assert.equal(server.connect!.OutgoingViolations, 0);
}

/** A raw WebSocket on /v1/connect/ws: the upgrade by hand, then frames we build ourselves. */
class RawSocket {
  readonly Sock: Socket;
  bClosed = false;
  Received = 0;
  private constructor(sock: Socket) {
    this.Sock = sock;
    sock.on('close', () => (this.bClosed = true));
    sock.on('error', () => undefined);
  }

  static async Open(server: JamServer): Promise<RawSocket> {
    const sock = netConnect(server.port, '127.0.0.1');
    const raw = new RawSocket(sock);
    await new Promise<void>((resolve, reject) => {
      sock.once('connect', () => resolve());
      sock.once('error', reject);
    });
    const key = randomBytes(16).toString('base64');
    sock.write(`GET /v1/connect/ws HTTP/1.1\r\nHost: 127.0.0.1:${server.port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: ${key}\r\nSec-WebSocket-Version: 13\r\n\r\n`);
    await new Promise<void>((resolve, reject) => {
      let head = '';
      const onData = (d: Buffer): void => {
        head += d.toString('latin1');
        if (head.includes('\r\n\r\n')) {
          sock.off('data', onData);
          if (!head.startsWith('HTTP/1.1 101')) reject(new Error(head.split('\r\n')[0]));
          else resolve();
        }
      };
      sock.on('data', onData);
    });
    sock.on('data', (d: Buffer) => (raw.Received += d.length));
    return raw;
  }

  /** One masked client frame. */
  static Frame(opcode: number, payload: Buffer, bFin: boolean): Buffer {
    const mask = randomBytes(4);
    const len = payload.length;
    const head = len < 126 ? Buffer.from([(bFin ? 0x80 : 0) | opcode, 0x80 | len]) : Buffer.from([(bFin ? 0x80 : 0) | opcode, 0x80 | 126, len >> 8, len & 0xff]);
    const body = Buffer.alloc(len);
    for (let i = 0; i < len; i++) body[i] = payload[i]! ^ mask[i & 3]!;
    return Buffer.concat([head, mask, body]);
  }

  async WaitClosed(timeoutMs = 5000): Promise<void> {
    await eventually(() => this.bClosed || undefined, timeoutMs, 'raw socket closed');
  }
}

test('fragment flood (ws DoS): a message split into more fragments than the cap closes the socket', async () => {
  const server = await startServer();
  const raw = await RawSocket.Open(server);
  await eventually(() => server.connect!.ConnectionCount() === 1 || undefined, 2000, 'raw socket counted');
  const frames: Buffer[] = [RawSocket.Frame(0x1, Buffer.from('{'), false)];
  for (let i = 0; i < 200; i++) frames.push(RawSocket.Frame(0x0, Buffer.alloc(0), false));
  raw.Sock.write(Buffer.concat(frames));
  await raw.WaitClosed();
  assert.equal(server.connect!.ConnectionCount(), 0);
  await server.close();
});

test('ping flood from a client that never reads: the socket is cut instead of buffering pongs', async () => {
  const server = await startServer({ heartbeatIntervalMs: 600000 });
  const raw = await RawSocket.Open(server);
  await eventually(() => server.connect!.ConnectionCount() === 1 || undefined, 2000, 'raw socket counted');
  raw.Sock.pause(); // never read: every pong the server writes stays queued
  const ping = RawSocket.Frame(0x9, Buffer.alloc(125, 1), true);
  const batch = Buffer.concat(Array.from({ length: 1000 }, () => ping));
  for (let i = 0; i < 200 && !raw.bClosed; i++) {
    if (!raw.Sock.write(batch)) await new Promise((r) => setTimeout(r, 5));
  }
  await eventually(() => server.connect!.ConnectionCount() === 0 || undefined, 10000, 'server cut the flooder');
  raw.Sock.destroy();
  await server.close();
});

test('X-Forwarded-For spoofing: rotating the header does not reset the per-IP pairing limit', async () => {
  for (const bTrust of [false, true]) {
    const server = await startServer({ trustProxy: bTrust, connectPairHelloBucket: [2, 0.001], connectPairGlobalBucket: [1000, 100] });
    const sockets: ConnectSocket[] = [];
    let limited = 0;
    for (let i = 0; i < 6; i++) {
      // A client behind the proxy can put anything in front; the proxy appends the real peer last.
      const spoof = `${10 + i}.${i}.${i}.${i}`;
      const headers = { 'X-Forwarded-For': bTrust ? `${spoof}, 198.51.100.7` : spoof };
      const j = await Joiner.Start(server, randomPairCode(), headers);
      sockets.push(j.Socket);
      await j.Socket.WaitClosed();
      if (j.Socket.Messages.some((m) => m.type === 'error' && m.payload.code === 'rate_limited')) limited++;
    }
    assert.equal(limited, 4, `trustProxy=${bTrust}: only the burst of 2 gets through`);
    await done(server, sockets);
  }
});

test('distributed code guessing: the server-wide limit holds whatever the source address', async () => {
  const server = await startServer({ trustProxy: true, connectPairHelloBucket: [5, 1], connectPairGlobalBucket: [3, 0.001] });
  const sockets: ConnectSocket[] = [];
  let limited = 0;
  for (let i = 0; i < 8; i++) {
    const j = await Joiner.Start(server, randomPairCode(), { 'X-Forwarded-For': `203.0.113.${i + 1}` });
    sockets.push(j.Socket);
    await j.Socket.WaitClosed();
    if (j.Socket.Messages.some((m) => m.type === 'error' && m.payload.code === 'rate_limited')) limited++;
  }
  assert.equal(limited, 5);
  await done(server, sockets);
});

test('more guesses per socket: a pairing socket cannot redeem a second code', async () => {
  const server = await startServer();
  const a = await Device.Create();
  const sa = await a.Join(server);
  const first = await pairCode(a);
  const second = await pairCode(await (async () => {
    const b = await Device.Create(a.Secret);
    await b.Join(server);
    return b;
  })());
  const j = await Joiner.Start(server, first.code);
  await j.Socket.Next('pair_waiting');
  j.Socket.Send('pair_hello', { connect: 1, code: second.code, commitment: await cc.commitment(j.PairKey.publicRaw, j.Nonce) });
  const e = await j.Socket.Next('error');
  assert.equal(e.payload.code, 'bad_request');
  assert.equal(server.connect!.ActiveCodeCount(), 1, 'the second code is still unredeemed');
  await done(server, [sa, j.Socket]);
});

test('cross-site WebSocket hijacking: a foreign or opaque ("null") Origin is refused before the upgrade', async () => {
  const server = await startServer({ connectWebOrigin: 'https://52.19.60.1' });
  for (const origin of ['https://evil.example', 'null', 'https://52.19.60.1.evil.example', 'http://52.19.60.1']) {
    const status = await new Promise<number>((resolve) => {
      const ws = new WebSocket(`ws://127.0.0.1:${server.port}/v1/connect/ws`, { headers: { Origin: origin } });
      ws.on('unexpected-response', (_r, res) => resolve(res.statusCode ?? 0));
      ws.on('open', () => resolve(101));
      ws.on('error', () => undefined);
    });
    assert.equal(status, 403, origin);
  }
  await server.close();
});

test('denylist flood: remove_device with made-up ids cannot grow server memory without bound', async () => {
  const server = await startServer({ frameBucket: [100000, 100000] });
  const a = await Device.Create();
  const sa = await a.Join(server);
  for (let i = 0; i < 2000; i++) sa.Send('remove_device', { device_id: randomBytes(16).toString('base64url') });
  await eventually(() => sa.Count('ack') === 2000 || undefined, 10000, 'all acks');
  assert.ok(server.connect!.DeniedCount() <= 32,`denylist capped (got ${server.connect!.DeniedCount()})`);
  await done(server, [sa]);
});

test('relay amplification: broadcasts are budgeted by delivered bytes, not just by frames', async () => {
  const server = await startServer({ frameBucket: [100000, 100000], connectRelayBucket: [1000, 1000], connectRelayBytesBucket: [200000, 1] });
  const devices: Device[] = [];
  const sockets: ConnectSocket[] = [];
  const first = await Device.Create();
  devices.push(first);
  for (let i = 1; i < 10; i++) devices.push(await Device.Create(first.Secret));
  for (const d of devices) sockets.push(await d.Join(server));
  // About 20 KB sealed x 9 recipients = 180 KB per broadcast: the second is over the 200 KB budget.
  const big = { blob: 'x'.repeat(15000) };
  for (let i = 0; i < 3; i++) await devices[0]!.SendBox('presence', big);
  const e = await sockets[0]!.Next('error');
  assert.equal(e.payload.code, 'rate_limited');
  assert.match(e.payload.message, /data/);
  await new Promise((r) => setTimeout(r, 100));
  assert.equal(devices[1]!.Received.length, 1, 'only the first broadcast went out');
  // The same box to one device costs a ninth: it still fits what is left.
  await devices[0]!.SendBox('presence', { small: true }, devices[1]!.DeviceId);
  await eventually(() => devices[1]!.Received.length === 2 || undefined, 2000, 'small direct box');
  await done(server, sockets);
});

test('low-order X25519 keys (the remote\'s crypto): every small-order point is refused, never an all-zero key', async () => {
  // The points of order 1, 2, 4 and 8 on Curve25519 (libsodium's list, with the non-canonical p and
  // p + 1), then the same with the top bit set, which RFC 7748 masks off. The same list as the
  // engine's ConnectCrypto.X25519RefusesEveryLowOrderPoint.
  const canonical = [
    '0000000000000000000000000000000000000000000000000000000000000000',
    '0100000000000000000000000000000000000000000000000000000000000000',
    'e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800',
    '5f9c95bca3508c24b1d0b1559c83ef5b04445cc4581c8e86d8224eddd09f1157',
    'ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f',
    'edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f',
    'eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f',
  ];
  const lowOrder = [...canonical, ...canonical.map((h) => h.slice(0, 62) + (parseInt(h.slice(62), 16) | 0x80).toString(16))];
  const mine = await cc.newPairKey();
  for (const hex of lowOrder) {
    const b64 = cc.b64url(Buffer.from(hex, 'hex'));
    await assert.rejects(cc.sharedSecret(mine.privateKey, b64), hex);
  }
});
