// Only signalling uses Mumble. No video, audio or raw SDP travels as a single packet.
export const DATA_ID = 'org.mumble.screenshare.v1';
export const PACKET_LIMIT = 900;
const CHUNK = 640;
const MAX_PARTS = 64;
const MAX_MESSAGE = 32768;
const TOKEN = /^[a-f0-9]{24}$/;
export const isToken = value => typeof value === 'string' && TOKEN.test(value);
export function token() {
  return [...crypto.getRandomValues(new Uint8Array(12))].map(x => x.toString(16).padStart(2, '0')).join('');
}
const base64 = bytes => btoa(String.fromCharCode(...bytes));
const unbase64 = text => Uint8Array.from(atob(text), x => x.charCodeAt(0));

async function collect(stream, limit) {
  const reader = stream.getReader();
  const parts = [];
  let length = 0;
  try {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) break;
      length += value.length;
      if (length > limit) throw new Error('Signalling message exceeds limit');
      parts.push(value);
    }
  } finally { await reader.cancel().catch(() => {}); reader.releaseLock(); }
  const bytes = new Uint8Array(length);
  let offset = 0;
  for (const part of parts) { bytes.set(part, offset); offset += part.length; }
  return bytes;
}

export async function encode(message, id = token()) {
  const bytes = new TextEncoder().encode(JSON.stringify(message));
  if (bytes.length > MAX_MESSAGE) throw new Error('Signalling message exceeds limit');
  const zipped = await collect(new Blob([bytes]).stream().pipeThrough(new CompressionStream('deflate')), MAX_MESSAGE + 1024);
  const body = base64(zipped);
  const n = Math.ceil(body.length / CHUNK);
  if (n > MAX_PARTS) throw new Error('Too many signalling fragments');
  return Array.from({ length: n }, (_, i) => JSON.stringify({ v: 1, t: 'd', id, i, n, b: body.slice(i * CHUNK, (i + 1) * CHUNK) }));
}

export class Signaler {
  constructor({ transmit, message, presence = () => {}, acceptMessages = () => true,
                error = () => {}, now = () => Date.now(), interval = 1250 }) {
    Object.assign(this, { transmit, message, presence, acceptMessages, error, now, interval });
    this.queue = [];
    this.pending = new Map();
    this.assemblies = new Map();
    this.seen = new Map();
    this.nextSend = 0;
    this.generation = 0;
    this.peerGenerations = new Map();
  }
  enqueue(peer, raw, id = null, last = false, priority = false) {
    if (raw.length > PACKET_LIMIT || this.queue.length >= 256) throw new Error('Signalling queue full');
    const item = { peer, raw, id, last };
    if (priority) this.queue.unshift(item); else this.queue.push(item);
  }
  announce(session = '', sourceState = '') {
    // A native broadcast is ONE sendData call addressed to all current channel peers.
    // Coalesce stale presence changes before sending.
    this.queue = this.queue.filter(x => x.id !== 'presence');
    const packet = { v: 1, t: 'p', s: session };
    if (session && (sourceState === 'minimized' || sourceState === 'unavailable')) packet.c = sourceState;
    this.enqueue(null, JSON.stringify(packet), 'presence');
  }
  async send(peer, message) {
    if (this.pending.size >= 16) throw new Error('Too many pending connections');
    const generation = this.generation;
    const peerGeneration = this.peerGenerations.get(peer) || 0;
    const id = token();
    const frames = await encode(message, id);
    if (this.generation !== generation) throw new Error('Channel changed');
    if ((this.peerGenerations.get(peer) || 0) !== peerGeneration) throw new Error('Peer left the channel');
    if (this.pending.size >= 16) throw new Error('Too many pending connections');
    if (this.queue.length + frames.length > 256) throw new Error('Signalling queue full');
    return new Promise((resolve, reject) => {
      this.pending.set(id, { peer, frames, resolve, reject, attempts: 0, lastSent: null, created: this.now() });
      frames.forEach((raw, i) => this.enqueue(peer, raw, id, i === frames.length - 1));
    });
  }
  async receive(peer, raw) {
    if (typeof raw !== 'string' || raw.length > PACKET_LIMIT) return;
    let p;
    try { p = JSON.parse(raw); } catch { return; }
    if (!p || p.v !== 1) return;
    if (p.t === 'p') {
      if (p.s === '' || isToken(p.s)) {
        const sourceState = p.s && (p.c === 'minimized' || p.c === 'unavailable') ? p.c : '';
        this.presence(peer, p.s, sourceState);
      }
      return;
    }
    if (!this.acceptMessages() || !isToken(p.id)) return;
    if (p.t === 'a') {
      const sent = this.pending.get(p.id);
      if (sent?.peer !== peer) return;
      this.pending.delete(p.id);
      this.queue = this.queue.filter(x => x.id !== p.id);
      sent.resolve();
      return;
    }
    if (p.t !== 'd' || !Number.isInteger(p.n) || p.n < 1 || p.n > MAX_PARTS ||
        !Number.isInteger(p.i) || p.i < 0 || p.i >= p.n || typeof p.b !== 'string' ||
        p.b.length < 1 || p.b.length > CHUNK || !/^[A-Za-z0-9+/=]+$/.test(p.b)) return;
    const key = `${peer}:${p.id}`;
    const acknowledgement = JSON.stringify({ v: 1, t: 'a', id: p.id });
    const ack = () => {
      if (this.queue.length < 256 && !this.queue.some(x => x.peer === peer && x.raw === acknowledgement))
        this.enqueue(peer, acknowledgement, null, false, true);
    };
    if (this.seen.has(key)) { ack(); return; }
    let entry = this.assemblies.get(key);
    if (!entry) {
      if (this.assemblies.size >= 64 || [...this.assemblies.keys()].filter(k => k.startsWith(`${peer}:`)).length >= 4) return;
      entry = { parts: new Map(), n: p.n, expires: this.now() + 120000, processing: false };
      this.assemblies.set(key, entry);
    }
    if (entry.n !== p.n || entry.processing) return;
    entry.parts.set(p.i, p.b);
    if (entry.parts.size !== entry.n) return;
    entry.processing = true;
    const generation = this.generation;
    const peerGeneration = this.peerGenerations.get(peer) || 0;
    try {
      const text = Array.from({ length: entry.n }, (_, i) => entry.parts.get(i)).join('');
      const bytes = await collect(new Blob([unbase64(text)]).stream().pipeThrough(new DecompressionStream('deflate')), MAX_MESSAGE);
      const message = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(bytes));
      if (!message || typeof message !== 'object' || Array.isArray(message)) return;
      if (this.generation !== generation || (this.peerGenerations.get(peer) || 0) !== peerGeneration || this.assemblies.get(key) !== entry) return;
      this.seen.set(key, this.now() + 180000);
      if (this.seen.size > 256) this.seen.delete(this.seen.keys().next().value);
      ack();
      await this.message(peer, message);
    } catch (e) { this.error(e); }
    finally { if (this.assemblies.get(key) === entry) this.assemblies.delete(key); }
  }
  tick() {
    const now = this.now();
    for (const [key, entry] of this.assemblies) if (entry.expires <= now) this.assemblies.delete(key);
    for (const [key, expires] of this.seen) if (expires <= now) this.seen.delete(key);
    for (const [id, entry] of this.pending) {
      if (now - entry.created > 180000 || (entry.lastSent !== null && now - entry.lastSent > 20000 && entry.attempts >= 2)) {
        this.pending.delete(id);
        this.queue = this.queue.filter(x => x.id !== id);
        entry.reject(new Error('Connection setup timed out; the server may limit plugin messages.'));
      } else if (entry.lastSent !== null && now - entry.lastSent > 20000) {
        if (this.queue.length + entry.frames.length > 256) continue;
        entry.attempts++;
        entry.lastSent = null;
        entry.frames.forEach((raw, i) => this.enqueue(entry.peer, raw, id, i === entry.frames.length - 1));
      }
    }
    if (now < this.nextSend || !this.queue.length) return;
    const item = this.queue.shift();
    this.nextSend = now + this.interval;
    try { this.transmit(item.peer, item.raw); } catch (e) { this.error(e); }
    if (item.last && this.pending.has(item.id)) this.pending.get(item.id).lastSent = now;
  }
  removePeer(peer) {
    this.peerGenerations.set(peer, (this.peerGenerations.get(peer) || 0) + 1);
    this.queue = this.queue.filter(x => x.peer !== peer);
    for (const [id, entry] of this.pending) if (entry.peer === peer) { this.pending.delete(id); entry.reject(new Error('Peer left the channel')); }
    for (const key of this.assemblies.keys()) if (key.startsWith(`${peer}:`)) this.assemblies.delete(key);
    for (const key of this.seen.keys()) if (key.startsWith(`${peer}:`)) this.seen.delete(key);
  }
  reset() {
    this.generation++;
    this.peerGenerations.clear();
    for (const entry of this.pending.values()) entry.reject(new Error('Screen sharing stopped'));
    this.pending.clear(); this.queue.length = 0; this.assemblies.clear(); this.seen.clear();
  }
}
