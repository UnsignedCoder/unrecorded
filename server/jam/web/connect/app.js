// Unrecorded Remote (plan 10.10.6, ADR-0203): a phone controls the user's own Unrecorded devices.
//
// Security rules this file keeps (docs/SECURITY.md, "Connect: the phone remote"):
// - Everything another device says is plain text: rendered with textContent only. No innerHTML,
//   no eval, no inline handlers (the CSP forbids them anyway).
// - The group key lives in IndexedDB as non-extractable CryptoKeys; the group token and the
//   pairing code never go into a URL (a #pair= fragment from a QR code is read once and erased
//   from the address bar and history before anything else happens).
// - Every message from another device is a sealed box: opened, replay-checked, shape-checked,
//   and dropped if anything is off.
// - Artwork loads only from YouTube's image hosts (the CSP enforces the same list).
import * as cc from './connect-crypto.js';

const $ = (id) => document.getElementById(id);
const PRESENCE_EVERY_MS = 5000;
const PRESENCE_TIMEOUT_MS = 15000;
const IMAGE_HOST = /^https:\/\/([a-z0-9-]+\.)*(ytimg\.com|ggpht\.com|googleusercontent\.com)\//;

// ---------------------------------------------------------------- storage

function db() {
  return new Promise((resolve, reject) => {
    const r = indexedDB.open('unrecorded-remote', 1);
    r.onupgradeneeded = () => r.result.createObjectStore('kv');
    r.onsuccess = () => resolve(r.result);
    r.onerror = () => reject(r.error);
  });
}
async function kvGet(key) {
  const d = await db();
  return new Promise((resolve, reject) => {
    const r = d.transaction('kv').objectStore('kv').get(key);
    r.onsuccess = () => resolve(r.result);
    r.onerror = () => reject(r.error);
  });
}
async function kvSet(key, value) {
  const d = await db();
  return new Promise((resolve, reject) => {
    const t = d.transaction('kv', 'readwrite');
    if (value === undefined) t.objectStore('kv').delete(key);
    else t.objectStore('kv').put(value, key);
    t.oncomplete = () => resolve();
    t.onerror = () => reject(t.error);
  });
}

/** Stores what the phone needs from a group secret, without keeping the secret itself. */
async function adoptSecret(secretBytes, name) {
  const group = await cc.deriveGroup(secretBytes);
  const device = (await kvGet('device')) ?? (await cc.newDeviceKey(false));
  const state = { token: group.token, boxKey: group.boxKey, groupId: group.groupId, device, name };
  await kvSet('device', device);
  await kvSet('group', state);
  return state;
}

// ---------------------------------------------------------------- small UI helpers

function show(screen) {
  for (const s of document.querySelectorAll('.screen')) s.hidden = s.id !== `screen-${screen}`;
}
function setStatus(text) {
  $('status').textContent = text;
}
function el(tag, cls, text) {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (text !== undefined) e.textContent = String(text);
  return e;
}
function fmt(ms) {
  const s = Math.max(0, Math.floor(ms / 1000));
  return `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}`;
}
const str = (v, max) => (typeof v === 'string' && v.length <= max ? v : null);
const int = (v, lo, hi) => (Number.isInteger(v) && v >= lo && v <= hi ? v : null);

function validTrack(t) {
  if (!t || typeof t !== 'object') return null;
  const video_id = typeof t.video_id === 'string' && /^[A-Za-z0-9_-]{11}$/.test(t.video_id) ? t.video_id : null;
  const title = str(t.title, 200);
  const artist = str(t.artist, 200);
  if (!video_id || !title || artist === null) return null;
  const out = { video_id, title, artist, duration_ms: int(t.duration_ms, 0, 86400000) ?? 0 };
  if (typeof t.thumbnail_url === 'string' && t.thumbnail_url.length <= 512 && IMAGE_HOST.test(t.thumbnail_url)) out.thumbnail_url = t.thumbnail_url;
  return out;
}

function validPresence(p) {
  if (!p || typeof p !== 'object') return null;
  const name = str(p.name, 64);
  const types = ['desktop', 'laptop', 'phone', 'tablet', 'web'];
  const states = ['idle', 'loading', 'playing', 'paused'];
  if (!name || !types.includes(p.type) || !states.includes(p.state)) return null;
  return {
    name,
    type: p.type,
    canPlay: p.can_play === true,
    active: p.active === true,
    epoch: int(p.epoch, 0, Number.MAX_SAFE_INTEGER) ?? 0,
    state: p.state,
    now: p.now ? validTrack(p.now) : null,
    posMs: int(p.pos_ms, 0, 86400000) ?? 0,
    atServerMs: int(p.at_server_ms, 0, Number.MAX_SAFE_INTEGER) ?? 0,
    durationMs: int(p.duration_ms, 0, 86400000) ?? 0,
    volume: int(p.volume, 0, 100) ?? 0,
    muted: p.muted === true,
    shuffle: p.shuffle === true,
    repeat: ['off', 'all', 'one'].includes(p.repeat) ? p.repeat : 'off',
  };
}

// ---------------------------------------------------------------- connection

const app = {
  group: null,
  ws: null,
  seq: 0,
  selfId: '',
  boot: cc.newBootId(),
  n: 0,
  replay: new cc.ReplayGuard(),
  offset: 0,
  bestRtt: Infinity,
  pings: new Map(),
  devices: new Map(), // id -> {presence, seenAt}
  selected: null,
  queue: null,
  reconnectMs: 500,
  presenceTimer: 0,
  tickTimer: 0,
  dragging: false,
};

const serverNow = () => Date.now() + app.offset;

function wsUrl() {
  return `${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/v1/connect/ws`;
}

function sendFrame(ws, type, payload) {
  if (ws.readyState !== WebSocket.OPEN) return;
  ws.send(JSON.stringify({ type, seq: ++app.seq, ts: Date.now(), payload }));
}

async function sendBox(kind, body, to) {
  if (!app.ws || !app.group || !app.selfId) return;
  const plain = cc.envelope(app.boot, ++app.n, serverNow(), kind, body);
  const box = await cc.seal(app.group.boxKey, cc.boxAad(app.group.groupId, app.selfId, to), plain);
  sendFrame(app.ws, 'relay', to ? { to, box } : { box });
}

function presenceBody() {
  return { name: app.group.name, type: 'phone', can_play: false, active: false, epoch: 0, state: 'idle', pos_ms: 0, at_server_ms: Math.floor(serverNow()), duration_ms: 0, volume: 0, muted: false, shuffle: false, repeat: 'off', queue_len: 0 };
}

function connect() {
  const ws = new WebSocket(wsUrl());
  app.ws = ws;
  app.seq = 0;
  setStatus('Connecting…');
  ws.onmessage = (e) => void onFrame(ws, e.data);
  ws.onclose = (e) => {
    if (app.ws !== ws) return;
    app.ws = null;
    app.selfId = '';
    clearInterval(app.presenceTimer);
    if (e.code === 4003 || e.code === 4006) {
      void forget('This phone was removed from your devices, or the group changed. Pair it again.');
      return;
    }
    setStatus('Offline: retrying…');
    setTimeout(() => app.group && connect(), app.reconnectMs);
    app.reconnectMs = Math.min(15000, app.reconnectMs * 2);
  };
}

async function onFrame(ws, data) {
  let m;
  try {
    m = JSON.parse(data);
  } catch {
    return;
  }
  if (!m || typeof m.type !== 'string' || typeof m.payload !== 'object' || m.payload === null) return;
  const p = m.payload;
  switch (m.type) {
    case 'challenge': {
      const sig = await cc.signHello(app.group.device.privateKey, p.nonce, app.group.device.publicKey);
      sendFrame(ws, 'hello', { connect: 1, group_token: app.group.token, public_key: app.group.device.publicKey, signature: sig });
      return;
    }
    case 'welcome':
      app.selfId = p.device_id;
      app.reconnectMs = 500;
      app.offset = p.server_time_ms - Date.now();
      setStatus('Connected');
      for (let i = 0; i < 5; i++) setTimeout(() => ping(ws), i * 150);
      void sendBox('presence', presenceBody());
      clearInterval(app.presenceTimer);
      app.presenceTimer = setInterval(() => {
        void sendBox('presence', presenceBody());
        ping(ws);
      }, PRESENCE_EVERY_MS);
      show(app.selected ? 'control' : 'devices');
      render();
      return;
    case 'pong': {
      const t0 = app.pings.get(p.ping_id);
      if (t0 === undefined) return;
      app.pings.delete(p.ping_id);
      const t1 = performance.now();
      const rtt = t1 - t0;
      if (rtt < app.bestRtt) {
        app.bestRtt = rtt;
        app.offset = p.server_time_ms - (Date.now() - rtt / 2);
      }
      return;
    }
    case 'device_offline':
      app.devices.delete(p.device_id);
      if (app.selected === p.device_id) app.selected = null;
      render();
      return;
    case 'relay':
      await onBox(p);
      return;
    case 'error':
      if (p.code === 'group_retired') setStatus('This group was replaced.');
      return;
    default:
      return;
  }
}

function ping(ws) {
  const id = Math.floor(Math.random() * 4294967295);
  app.pings.set(id, performance.now());
  if (app.pings.size > 16) app.pings.delete(app.pings.keys().next().value);
  sendFrame(ws, 'ping', { ping_id: id, client_ts: Math.floor(performance.now()) });
}

async function onBox(p) {
  if (typeof p.from !== 'string' || !p.box) return;
  let env;
  try {
    const plain = await cc.open(app.group.boxKey, cc.boxAad(app.group.groupId, p.from, p.to_all ? undefined : app.selfId), p.box);
    env = JSON.parse(plain);
  } catch {
    return; // not from our group, or changed on the way: drop
  }
  if (!env || env.v !== 1 || typeof env.kind !== 'string' || typeof env.body !== 'object' || env.body === null) return;
  if (!app.replay.accept(p.from, env, serverNow())) return;
  const b = env.body;
  switch (env.kind) {
    case 'presence': {
      const pres = validPresence(b);
      if (!pres) return;
      app.devices.set(p.from, { presence: pres, seenAt: performance.now() });
      render();
      return;
    }
    case 'queue_state': {
      if (!Array.isArray(b.items) || b.items.length > 100) return;
      const items = [];
      for (const it of b.items) {
        const track = validTrack(it && it.track);
        if (track && typeof it.id === 'string' && /^[0-9]{1,19}$/.test(it.id)) items.push({ id: it.id, track });
      }
      app.queue = { from: p.from, index: int(b.index, 0, 100000) ?? 0, items };
      renderQueue();
      return;
    }
    case 'rekey': {
      if (typeof b.group_secret !== 'string') return;
      let secret;
      try {
        secret = cc.unb64url(b.group_secret);
      } catch {
        return;
      }
      if (secret.length !== 32) return;
      await sendBox('rekey_ack', {}, p.from);
      app.group = await adoptSecret(secret, app.group.name);
      app.devices.clear();
      app.ws?.close(1000);
      return;
    }
    default:
      return; // commands and transfers are for devices that play
  }
}

// ---------------------------------------------------------------- control

function activeDevice() {
  let best = null;
  for (const [id, d] of app.devices) {
    if (!d.presence.active) continue;
    if (!best || d.presence.epoch > best.d.presence.epoch || (d.presence.epoch === best.d.presence.epoch && id > best.id)) best = { id, d };
  }
  return best;
}

let cmdN = 0;
function command(to, action, extra = {}) {
  if (!to) return;
  void sendBox('command', { cmd_id: `p${Date.now().toString(36)}${(++cmdN).toString(36)}`, action, ...extra }, to);
}

function render() {
  const now = performance.now();
  for (const [id, d] of app.devices) if (now - d.seenAt > PRESENCE_TIMEOUT_MS) app.devices.delete(id);
  const list = $('device-list');
  list.replaceChildren();
  const players = [...app.devices.entries()].filter(([, d]) => d.presence.canPlay);
  $('devices-empty').hidden = players.length > 0;
  const active = activeDevice();
  for (const [id, d] of players) {
    const li = el('li', active && active.id === id ? 'active' : '');
    li.tabIndex = 0;
    li.setAttribute('role', 'button');
    li.append(el('span', 'name', d.presence.name));
    const what = d.presence.now ? `${d.presence.state === 'playing' ? 'Playing' : 'Paused'}: ${d.presence.now.title} · ${d.presence.now.artist}` : 'Nothing playing';
    li.append(el('span', 'sub', what));
    const open = () => {
      app.selected = id;
      app.queue = null;
      void sendBox('queue_request', { req_id: `q${Date.now().toString(36)}` }, id);
      show('control');
      renderControl();
    };
    li.addEventListener('click', open);
    li.addEventListener('keydown', (e) => (e.key === 'Enter' || e.key === ' ') && open());
    list.append(li);
  }
  $('self-name').textContent = app.group ? app.group.name : '';
  if (app.selected) renderControl();
}

function renderControl() {
  const d = app.devices.get(app.selected);
  if (!d) {
    show('devices');
    return;
  }
  const p = d.presence;
  $('ctl-device').textContent = p.active ? `Playing on ${p.name}` : p.name;
  $('ctl-title').textContent = p.now ? p.now.title : 'Nothing playing';
  $('ctl-artist').textContent = p.now ? p.now.artist : '';
  const art = $('art');
  if (p.now && p.now.thumbnail_url) {
    if (art.src !== p.now.thumbnail_url) art.src = p.now.thumbnail_url;
    art.hidden = false;
  } else {
    art.hidden = true;
  }
  $('b-play').textContent = p.state === 'playing' ? '⏸' : '▶';
  $('b-shuffle').setAttribute('aria-pressed', String(p.shuffle));
  $('b-repeat').setAttribute('aria-pressed', String(p.repeat !== 'off'));
  $('b-repeat').textContent = p.repeat === 'one' ? '↺' : '↻';
  if (!app.dragging) $('volume').value = String(p.volume);
  const sel = $('move-to');
  const current = sel.value;
  sel.replaceChildren();
  for (const [id, other] of app.devices) {
    if (!other.presence.canPlay) continue;
    const o = el('option', '', other.presence.name);
    o.value = id;
    sel.append(o);
  }
  sel.value = app.devices.has(current) && current !== app.selected ? current : app.selected;
  tick();
}

function position(p) {
  if (p.state !== 'playing') return p.posMs;
  return Math.min(p.durationMs || Infinity, p.posMs + Math.max(0, serverNow() - p.atServerMs));
}

function tick() {
  const d = app.selected && app.devices.get(app.selected);
  if (!d) return;
  const pos = position(d.presence);
  $('t-pos').textContent = fmt(pos);
  $('t-dur').textContent = fmt(d.presence.durationMs);
  if (!app.dragging) $('seek').value = String(d.presence.durationMs > 0 ? Math.round((pos / d.presence.durationMs) * 1000) : 0);
}

function renderQueue() {
  const ol = $('queue');
  ol.replaceChildren();
  if (!app.queue || app.queue.from !== app.selected) return;
  app.queue.items.forEach((it, i) => {
    if (i === 0) return; // the current track is shown above
    const li = el('li');
    const text = el('span', 'q-text');
    text.append(el('span', 'q-title', it.track.title), el('span', 'q-artist', it.track.artist));
    const play = el('button', '', 'Play');
    play.type = 'button';
    play.addEventListener('click', () => command(app.selected, 'queue_jump', { item: it.id }));
    const remove = el('button', '', 'Remove');
    remove.type = 'button';
    remove.setAttribute('aria-label', `Remove ${it.track.title}`);
    remove.addEventListener('click', () => {
      command(app.selected, 'queue_remove', { item: it.id });
      li.remove();
    });
    li.append(text, play, remove);
    ol.append(li);
  });
}

function wireControls() {
  $('back').addEventListener('click', () => {
    app.selected = null;
    show('devices');
    render();
  });
  $('b-play').addEventListener('click', () => command(app.selected, 'toggle'));
  $('b-next').addEventListener('click', () => command(app.selected, 'next'));
  $('b-prev').addEventListener('click', () => command(app.selected, 'previous'));
  $('b-shuffle').addEventListener('click', () => {
    const d = app.devices.get(app.selected);
    command(app.selected, 'shuffle', { flag: !(d && d.presence.shuffle) });
  });
  $('b-repeat').addEventListener('click', () => {
    const d = app.devices.get(app.selected);
    const next = { off: 'all', all: 'one', one: 'off' }[d ? d.presence.repeat : 'off'];
    command(app.selected, 'repeat', { repeat: next });
  });
  const seek = $('seek');
  seek.addEventListener('pointerdown', () => (app.dragging = true));
  seek.addEventListener('change', () => {
    app.dragging = false;
    const d = app.devices.get(app.selected);
    if (d && d.presence.durationMs > 0) command(app.selected, 'seek', { pos_ms: Math.round((Number(seek.value) / 1000) * d.presence.durationMs) });
  });
  const vol = $('volume');
  let volTimer = 0;
  vol.addEventListener('input', () => {
    app.dragging = true;
    clearTimeout(volTimer);
    // Throttled: a slider drag is many events, the relay budget is per second.
    volTimer = setTimeout(() => command(app.selected, 'volume', { volume: Number(vol.value) }), 120);
  });
  vol.addEventListener('change', () => (app.dragging = false));
  $('move-to').addEventListener('change', () => {
    const to = $('move-to').value;
    const active = activeDevice();
    if (!active || to === active.id) return;
    void sendBox('transfer_request', { xfer_id: `x${Date.now().toString(36)}`, to }, active.id);
    app.selected = to;
  });
  $('forget').addEventListener('click', () => void forget('Forgotten. Pair again to use the remote.'));
}

async function forget(message) {
  await kvSet('group', undefined);
  app.group = null;
  app.devices.clear();
  app.selected = null;
  const ws = app.ws;
  app.ws = null;
  ws?.close(1000);
  clearInterval(app.presenceTimer);
  setStatus('');
  $('pair-error').textContent = message;
  show('pair');
}

// ---------------------------------------------------------------- pairing

async function pair(code, name) {
  $('pair-error').textContent = '';
  $('pair-go').disabled = true;
  const pk = await cc.newPairKey();
  const nonce = cc.randomBytes(16);
  const ws = new WebSocket(wsUrl());
  let pairKey = null;
  let finished = false;
  const fail = (text) => {
    if (finished) return;
    finished = true;
    $('pair-go').disabled = false;
    $('pair-error').textContent = text;
    show('pair');
    ws.close(1000);
  };
  $('check-cancel').onclick = () => {
    sendFrame(ws, 'pair_cancel', {});
    fail('Cancelled.');
  };
  ws.onclose = (e) => {
    if (finished) return;
    fail(e.code === 4004 ? 'That code is wrong or has expired. Ask for a new one.' : 'Pairing didn’t finish. Try again.');
  };
  ws.onmessage = async (e) => {
    let m;
    try {
      m = JSON.parse(e.data);
    } catch {
      return;
    }
    const p = m && m.payload;
    if (!p || typeof p !== 'object') return;
    try {
      switch (m.type) {
        case 'challenge':
          sendFrame(ws, 'pair_hello', { connect: 1, code, commitment: await cc.commitment(pk.publicRaw, nonce) });
          return;
        case 'pair_waiting':
          setStatus('Code accepted…');
          return;
        case 'pair_key': {
          const shared = await cc.sharedSecret(pk.privateKey, p.public_key);
          const s = await cc.pairSecrets(shared, p.pair_id, cc.unb64url(p.public_key), pk.publicRaw, nonce);
          pairKey = s.key;
          const info = await cc.seal(s.key, cc.PAIR_INFO_AAD, JSON.stringify({ name, type: 'phone' }));
          sendFrame(ws, 'pair_reveal', { public_key: pk.publicKey, nonce: cc.b64url(nonce), info });
          $('check-code').textContent = `${s.sas.slice(0, 3)} ${s.sas.slice(3)}`;
          show('check');
          return;
        }
        case 'pair_granted': {
          const g = JSON.parse(await cc.open(pairKey, cc.PAIR_GRANT_AAD, p.grant));
          const secret = cc.unb64url(g.group_secret);
          if (secret.length !== 32) throw new Error('bad grant');
          finished = true;
          app.group = await adoptSecret(secret, name);
          $('pair-go').disabled = false;
          ws.close(1000);
          connect();
          show('devices');
          return;
        }
        case 'pair_ended':
          fail(p.reason === 'declined' ? 'The other device said no.' : p.reason === 'expired' ? 'That took too long. Ask for a new code.' : 'Pairing stopped.');
          return;
        case 'error':
          if (p.code === 'rate_limited') fail('Too many tries. Wait a minute and try again.');
          return;
        default:
          return;
      }
    } catch {
      fail('Pairing failed (the other side didn’t check out).');
    }
  };
}

// ---------------------------------------------------------------- start

async function main() {
  // A QR code opens /connect/#pair=CODE: take the code, then erase it from the address bar and
  // history before doing anything else with it.
  let codeFromLink = null;
  const m = /^#pair=([0-9A-Za-z-]{8,9})$/.exec(location.hash);
  if (m) codeFromLink = cc.normaliseCode(m[1]);
  if (location.hash) history.replaceState(null, '', location.pathname);

  if (!globalThis.crypto || !crypto.subtle) {
    $('pair-error').textContent = 'This browser can’t do the cryptography the remote needs (open it over https).';
    show('pair');
    return;
  }
  wireControls();
  $('pair-form').addEventListener('submit', (e) => {
    e.preventDefault();
    const code = cc.normaliseCode($('pair-code').value);
    const name = $('pair-name').value.trim().slice(0, 64) || 'Phone';
    if (!code) {
      $('pair-error').textContent = 'A code is 8 letters and digits, like ABCD-1234.';
      return;
    }
    void pair(code, name).catch(() => {
      $('pair-go').disabled = false;
      $('pair-error').textContent = 'This browser can’t pair (it needs X25519 and Ed25519 in WebCrypto).';
    });
  });
  setInterval(() => {
    if (app.selected) tick();
  }, 500);
  setInterval(render, 5000);

  app.group = (await kvGet('group')) ?? null;
  if (app.group && !codeFromLink) {
    show('devices');
    connect();
    return;
  }
  if (codeFromLink) $('pair-code').value = `${codeFromLink.slice(0, 4)}-${codeFromLink.slice(4)}`;
  show('pair');
}

void main();
