// Local test server for the Jam transport conformance suite (JamTransportConformanceTests.cpp,
// ADR-0275). Node built-ins only (no npm install), 127.0.0.1 only, ephemeral ports. It makes a
// fresh ECDSA P-256 CA and leaf certificate on every start (nothing is written to disk), serves
// the same REST and WebSocket routes over plain HTTP and over TLS, and prints one JSON line:
//   {"event":"listening","port":..,"tlsPort":..,"caPem":"..","leafSha256":"..","caSha256":".."}
// It exits when its stdin closes (the test process is gone).
//
// WebSocket routes: /ws/echo (echo plus the "cmd:" commands below), /ws/refuse (HTTP 403),
// /ws/hang (never answers the upgrade). REST: /rest/echo, /rest/status/<n>, /rest/big,
// /rest/slow (never answers), /rest/redirect (302).

import crypto from 'node:crypto';
import http from 'node:http';
import https from 'node:https';

// ------------------------------------------------------------------ DER and certificates
function derLength(n) {
    if (n < 0x80) return Buffer.from([n]);
    const bytes = [];
    for (let x = n; x > 0; x = Math.floor(x / 256)) bytes.unshift(x & 0xff);
    return Buffer.from([0x80 | bytes.length, ...bytes]);
}
function tlv(tag, ...parts) {
    const body = Buffer.concat(parts);
    return Buffer.concat([Buffer.from([tag]), derLength(body.length), body]);
}
const seq = (...p) => tlv(0x30, ...p);
const set = (...p) => tlv(0x31, ...p);
const octets = (b) => tlv(0x04, b);
const bool = (v) => tlv(0x01, Buffer.from([v ? 0xff : 0x00]));
const bits = (b, unused = 0) => tlv(0x03, Buffer.concat([Buffer.from([unused]), b]));
const explicit = (n, ...p) => tlv(0xa0 | n, ...p);
function oid(text) {
    const arcs = text.split('.').map(Number);
    const out = [40 * arcs[0] + arcs[1]];
    for (const arc of arcs.slice(2)) {
        const chunk = [arc & 0x7f];
        for (let x = Math.floor(arc / 128); x > 0; x = Math.floor(x / 128)) chunk.unshift((x & 0x7f) | 0x80);
        out.push(...chunk);
    }
    return tlv(0x06, Buffer.from(out));
}
function integer(bytes) {
    return tlv(0x02, bytes[0] & 0x80 ? Buffer.concat([Buffer.from([0]), bytes]) : bytes);
}
function utcTime(d) {
    const p = (n) => String(n).padStart(2, '0');
    const s = `${p(d.getUTCFullYear() % 100)}${p(d.getUTCMonth() + 1)}${p(d.getUTCDate())}${p(d.getUTCHours())}${p(d.getUTCMinutes())}${p(d.getUTCSeconds())}Z`;
    return tlv(0x17, Buffer.from(s, 'ascii'));
}
const name = (cn) => seq(set(seq(oid('2.5.4.3'), tlv(0x0c, Buffer.from(cn, 'utf8')))));
const extension = (id, critical, der) => (critical ? seq(oid(id), bool(true), octets(der)) : seq(oid(id), octets(der)));
const ecdsaWithSha256 = seq(oid('1.2.840.10045.4.3.2'));
const keyId = (publicKey) => crypto.createHash('sha1').update(publicKey.export({ type: 'spki', format: 'der' })).digest();

function makeCertificate({ subject, issuer, publicKey, issuerPublicKey, signingKey, extensions }) {
    const serial = crypto.randomBytes(12);
    serial[0] = (serial[0] & 0x7f) | 0x01;
    const now = Date.now();
    const all = [
        ...extensions,
        extension('2.5.29.14', false, octets(keyId(publicKey))), // subject key identifier
        extension('2.5.29.35', false, seq(tlv(0x80, keyId(issuerPublicKey)))), // authority key identifier
    ];
    const tbs = seq(
        explicit(0, integer(Buffer.from([2]))), // v3
        integer(serial),
        ecdsaWithSha256,
        name(issuer),
        seq(utcTime(new Date(now - 3600_000)), utcTime(new Date(now + 86_400_000))),
        name(subject),
        publicKey.export({ type: 'spki', format: 'der' }),
        explicit(3, seq(...all)),
    );
    const signature = crypto.sign('sha256', tbs, signingKey); // DER ECDSA-Sig-Value
    return seq(tbs, ecdsaWithSha256, bits(signature));
}
const pem = (der) => `-----BEGIN CERTIFICATE-----\n${der.toString('base64').match(/.{1,64}/g).join('\n')}\n-----END CERTIFICATE-----\n`;
const sha256 = (b) => crypto.createHash('sha256').update(b).digest('hex');

const caKeys = crypto.generateKeyPairSync('ec', { namedCurve: 'P-256' });
const leafKeys = crypto.generateKeyPairSync('ec', { namedCurve: 'P-256' });
const caDer = makeCertificate({
    subject: 'Unrecorded transport test CA',
    issuer: 'Unrecorded transport test CA',
    publicKey: caKeys.publicKey,
    issuerPublicKey: caKeys.publicKey,
    signingKey: caKeys.privateKey,
    extensions: [
        extension('2.5.29.19', true, seq(bool(true))), // basicConstraints: CA
        extension('2.5.29.15', true, bits(Buffer.from([0x06]), 1)), // keyUsage: keyCertSign, cRLSign
    ],
});
const leafDer = makeCertificate({
    subject: '127.0.0.1',
    issuer: 'Unrecorded transport test CA',
    publicKey: leafKeys.publicKey,
    issuerPublicKey: caKeys.publicKey,
    signingKey: caKeys.privateKey,
    extensions: [
        extension('2.5.29.19', true, seq()), // basicConstraints: not a CA
        extension('2.5.29.15', true, bits(Buffer.from([0x80]), 7)), // keyUsage: digitalSignature
        extension('2.5.29.37', false, seq(oid('1.3.6.1.5.5.7.3.1'))), // serverAuth
        extension('2.5.29.17', false, seq(tlv(0x87, Buffer.from([127, 0, 0, 1])), tlv(0x82, Buffer.from('localhost', 'ascii')))),
    ],
});
// Self-check: Node must parse both and the leaf must verify against the CA.
const leafX509 = new crypto.X509Certificate(leafDer);
if (!leafX509.verify(caKeys.publicKey) || !new crypto.X509Certificate(caDer).verify(caKeys.publicKey)) {
    throw new Error('test certificate self-check failed');
}

// ------------------------------------------------------------------ state shared by all sockets
const state = { lastClose: 0 };
const held = new Set(); // sockets and responses kept open on purpose (hang, slow)

// ------------------------------------------------------------------ REST
function onRequest(req, res) {
    const chunks = [];
    req.on('data', (c) => chunks.push(c));
    req.on('end', () => {
        const body = Buffer.concat(chunks).toString('utf8');
        const url = req.url ?? '/';
        if (url === '/rest/echo') {
            const out = JSON.stringify({
                method: req.method,
                body,
                contentType: req.headers['content-type'] ?? '',
                accept: req.headers['accept'] ?? '',
                hasCookie: 'cookie' in req.headers,
                hasOrigin: 'origin' in req.headers,
                hasAuthorization: 'authorization' in req.headers,
            });
            res.writeHead(200, { 'Content-Type': 'application/json' });
            res.end(out);
        } else if (url.startsWith('/rest/status/')) {
            const status = Number(url.slice('/rest/status/'.length)) || 500;
            res.writeHead(status, { 'Content-Type': 'application/json' });
            res.end(JSON.stringify({ status }));
        } else if (url === '/rest/big') {
            res.writeHead(200, { 'Content-Type': 'application/json' });
            res.end('x'.repeat(256 * 1024 + 1));
        } else if (url === '/rest/slow') {
            held.add(res); // never answered
        } else if (url === '/rest/redirect') {
            res.writeHead(302, { Location: '/rest/echo' });
            res.end();
        } else {
            res.writeHead(404);
            res.end();
        }
    });
}

// ------------------------------------------------------------------ WebSocket (RFC 6455, server side)
function frame(opcode, payload, fin = true) {
    const len = payload.length;
    let head;
    if (len < 126) head = Buffer.from([(fin ? 0x80 : 0) | opcode, len]);
    else if (len < 65536) {
        head = Buffer.alloc(4);
        head[0] = (fin ? 0x80 : 0) | opcode;
        head[1] = 126;
        head.writeUInt16BE(len, 2);
    } else {
        head = Buffer.alloc(10);
        head[0] = (fin ? 0x80 : 0) | opcode;
        head[1] = 127;
        head.writeBigUInt64BE(BigInt(len), 2);
    }
    return Buffer.concat([head, payload]);
}
const closePayload = (code) => {
    const b = Buffer.alloc(2);
    b.writeUInt16BE(code, 0);
    return b;
};

function onUpgrade(req, socket) {
    const url = req.url ?? '/';
    socket.on('error', () => {});
    if (url === '/ws/refuse') {
        socket.end('HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n');
        return;
    }
    if (url === '/ws/hang') {
        held.add(socket);
        socket.on('close', () => held.delete(socket));
        return;
    }
    const key = req.headers['sec-websocket-key'];
    if (url !== '/ws/echo' || !key || (req.headers['upgrade'] ?? '').toLowerCase() !== 'websocket') {
        socket.end('HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n');
        return;
    }
    const accept = crypto.createHash('sha1').update(key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest('base64');
    socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
    const headers = req.headers;
    let buffer = Buffer.alloc(0);
    let message = null; // { opcode, parts: [] } while a fragmented message is open
    let closed = false;
    let probe = false; // a socket that asked for lastclose; its own close isn't recorded
    const send = (opcode, payload, fin = true) => {
        if (!closed) socket.write(frame(opcode, payload, fin));
    };
    const sendText = (text) => send(1, Buffer.from(text, 'utf8'));

    const onMessage = (text) => {
        if (text.startsWith('len:')) return sendText(`len:${Buffer.byteLength(text, 'utf8')}`);
        if (!text.startsWith('cmd:')) return sendText(text);
        const [, cmd, ...rest] = text.split(':');
        const arg = rest.join(':');
        switch (cmd) {
            case 'frag': {
                const [countText, ...bodyParts] = arg.split(':');
                const body = Buffer.from(bodyParts.join(':'), 'utf8');
                const count = Math.max(2, Number(countText) || 2);
                const step = Math.ceil(body.length / count);
                for (let i = 0; i < count; ++i) {
                    const piece = body.subarray(i * step, Math.min(body.length, (i + 1) * step));
                    send(i === 0 ? 1 : 0, piece, i === count - 1);
                    if (i === 0) send(9, Buffer.from('mid')); // a control frame inside the message
                }
                return;
            }
            case 'big':
                return sendText('x'.repeat(Number(arg)));
            case 'binary':
                return send(2, Buffer.from([1, 2, 3]));
            case 'close':
                send(8, closePayload(Number(arg)));
                setTimeout(() => socket.destroy(), 2000);
                return;
            case 'drop':
                return socket.destroy();
            case 'ping':
                return send(9, Buffer.from('p1'));
            case 'lastclose':
                probe = true;
                return sendText(`lastclose:${state.lastClose}`);
            case 'headers':
                return sendText(JSON.stringify(headers));
            case 'stall': {
                sendText('stalled');
                socket.pause();
                setTimeout(() => socket.resume(), Number(arg));
                return;
            }
            default:
                return sendText(`unknown:${cmd}`);
        }
    };

    // Incoming chunks are joined only once the frame being parsed is complete. Joining on every
    // chunk copied a 32 MB message about 500 times (quadratic: ~6 s of server time in the
    // back-pressure test, longer than the transports' 5 s send timeout).
    let pending = [];
    let pendingLength = 0;
    let need = 2; // bytes the parser needs before it can make progress
    socket.on('data', (chunk) => {
        pending.push(chunk);
        pendingLength += chunk.length;
        if (buffer.length + pendingLength < need) return;
        buffer = Buffer.concat([buffer, ...pending]);
        pending = [];
        pendingLength = 0;
        const wait = (bytes) => {
            need = bytes;
        };
        for (;;) {
            if (buffer.length < 2) return wait(2);
            const fin = (buffer[0] & 0x80) !== 0;
            const opcode = buffer[0] & 0x0f;
            const masked = (buffer[1] & 0x80) !== 0;
            let len = buffer[1] & 0x7f;
            let offset = 2;
            if (len === 126) {
                if (buffer.length < 4) return wait(4);
                len = buffer.readUInt16BE(2);
                offset = 4;
            } else if (len === 127) {
                if (buffer.length < 10) return wait(10);
                len = Number(buffer.readBigUInt64BE(2));
                offset = 10;
            }
            if (!masked) return socket.destroy(); // clients must mask
            if (buffer.length < offset + 4 + len) return wait(offset + 4 + len);
            const mask = buffer.subarray(offset, offset + 4);
            const payload = Buffer.from(buffer.subarray(offset + 4, offset + 4 + len));
            for (let i = 0; i < payload.length; ++i) payload[i] ^= mask[i & 3];
            buffer = buffer.subarray(offset + 4 + len);

            if (opcode === 8) {
                if (!probe) state.lastClose = payload.length >= 2 ? payload.readUInt16BE(0) : 1005;
                if (!closed) {
                    socket.write(frame(8, payload.subarray(0, 2)));
                    closed = true;
                }
                socket.end();
                return;
            }
            if (opcode === 9) {
                send(10, payload);
                continue;
            }
            if (opcode === 10) {
                sendText(`pong:${payload.toString('utf8')}`);
                continue;
            }
            if (opcode === 1 || opcode === 2) message = { opcode, parts: [payload] };
            else if (opcode === 0 && message) message.parts.push(payload);
            if (fin && message) {
                const whole = Buffer.concat(message.parts);
                const isText = message.opcode === 1;
                message = null;
                if (isText) onMessage(whole.toString('utf8'));
            }
        }
    });
}

// ------------------------------------------------------------------ start
const plain = http.createServer(onRequest);
const secure = https.createServer(
    { key: leafKeys.privateKey.export({ type: 'pkcs8', format: 'pem' }), cert: pem(leafDer) + pem(caDer), minVersion: 'TLSv1.2' },
    onRequest,
);
for (const server of [plain, secure]) {
    server.on('upgrade', onUpgrade);
    server.on('clientError', (_err, socket) => socket.destroy());
}
await new Promise((resolve) => plain.listen(0, '127.0.0.1', resolve));
await new Promise((resolve) => secure.listen(0, '127.0.0.1', resolve));
process.stdout.write(
    JSON.stringify({
        event: 'listening',
        port: plain.address().port,
        tlsPort: secure.address().port,
        caPem: pem(caDer),
        leafSha256: sha256(leafDer),
        caSha256: sha256(caDer),
    }) + '\n',
);
process.stdin.on('end', () => process.exit(0));
process.stdin.on('error', () => process.exit(0));
process.stdin.resume();
