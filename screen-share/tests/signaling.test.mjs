import test from 'node:test';
import assert from 'node:assert/strict';
import { Signaler, encode, PACKET_LIMIT, token } from '../web/signaling.mjs';

const flush = () => new Promise(resolve => setImmediate(resolve));
function pair(drop = () => false) {
  let time = 0;
  const received = [], sent = [], tasks = [];
  const endpoints = [0, 1].map(id => new Signaler({
    now: () => time,
    transmit: (peer, raw) => {
      sent.push({ id, peer, raw, time });
      if (!drop(id, JSON.parse(raw))) tasks.push(endpoints[1 - id].receive(id, raw));
    },
    message: (peer, message) => received.push({ peer, message }),
    error: e => { throw e; }
  }));
  return {
    endpoints, received, sent,
    async advance(ms) {
      for (let elapsed = 0; elapsed < ms; elapsed += 250) {
        time += 250;
        endpoints.forEach(endpoint => endpoint.tick());
        await Promise.all(tasks.splice(0));
        await flush();
      }
    }
  };
}

test('compresses, fragments and reconstructs real-sized descriptions below Mumble packet limit', async () => {
  const message = { type: 'offer', session: token(), description: { type: 'offer', sdp: Array.from({ length: 60 }, () => token()).join('\r\n') } };
  const frames = await encode(message);
  assert.ok(frames.length > 1);
  assert.ok(frames.every(frame => new TextEncoder().encode(frame).length <= PACKET_LIMIT));
  const received = [];
  const endpoint = new Signaler({ transmit() {}, message: (_, value) => received.push(value) });
  for (const raw of frames.toReversed()) await endpoint.receive(11, raw);
  assert.deepEqual(received, [message]);
});

test('paces all packets and acknowledgements, then resolves delivery', async () => {
  const p = pair();
  const message = { type: 'request', session: token() };
  let done = false;
  const delivery = p.endpoints[0].send(1, message).then(() => { done = true; });
  await new Promise(resolve => setTimeout(resolve, 25));
  await p.advance(10000);
  await delivery;
  assert.equal(done, true);
  assert.deepEqual(p.received, [{ peer: 0, message }]);
  for (const id of [0, 1]) {
    const times = p.sent.filter(x => x.id === id).map(x => x.time);
    for (let i = 1; i < times.length; i++) assert.ok(times[i] - times[i - 1] >= 1250);
  }
});

test('retries a silently dropped fragment and dispatches exactly once', async () => {
  let dropped = false;
  const p = pair((id, packet) => {
    if (id === 0 && packet.t === 'd' && !dropped) { dropped = true; return true; }
    return false;
  });
  const delivery = p.endpoints[0].send(1, { type: 'request', session: token() });
  await new Promise(resolve => setTimeout(resolve, 25));
  await p.advance(50000);
  await delivery;
  assert.equal(p.received.length, 1);
  assert.ok(p.sent.filter(x => x.id === 0 && JSON.parse(x.raw).t === 'd').length >= 2);
});

test('lost acknowledgement causes a retry without repeating the action', async () => {
  let dropped = false;
  const p = pair((id, packet) => {
    if (id === 1 && packet.t === 'a' && !dropped) { dropped = true; return true; }
    return false;
  });
  const delivery = p.endpoints[0].send(1, { type: 'request', session: token() });
  await new Promise(resolve => setTimeout(resolve, 25));
  await p.advance(50000);
  await delivery;
  assert.equal(p.received.length, 1);
});

test('another peer cannot acknowledge a message', async () => {
  const endpoint = new Signaler({ transmit() {}, message() {} });
  const delivery = endpoint.send(7, { type: 'request', session: token() });
  const cancelled = assert.rejects(delivery, /stopped/);
  await new Promise(resolve => setTimeout(resolve, 25));
  const id = [...endpoint.pending.keys()][0];
  assert.ok(id);
  await endpoint.receive(8, JSON.stringify({ v: 1, t: 'a', id }));
  assert.equal(endpoint.pending.size, 1);
  endpoint.reset(); await cancelled;
});

test('channel reset rejects queued delivery and discards fragments', async () => {
  const endpoint = new Signaler({ transmit() {}, message() {} });
  const delivery = endpoint.send(7, { type: 'request', session: token() });
  const cancelled = assert.rejects(delivery, /stopped/);
  await new Promise(resolve => setTimeout(resolve, 25));
  const frames = await encode({ data: Array.from({ length: 80 }, () => token()).join('') });
  await endpoint.receive(9, frames[0]);
  assert.equal(endpoint.assemblies.size, 1);
  endpoint.reset(); await cancelled;
  assert.equal(endpoint.assemblies.size, 0);
  assert.equal(endpoint.queue.length, 0);
});

test('reset during compression never queues a packet in the new channel', async () => {
  const endpoint = new Signaler({ transmit() {}, message() {} });
  const delivery = endpoint.send(7, { type: 'request', session: token() });
  endpoint.reset();
  await assert.rejects(delivery, /Channel changed/);
  assert.equal(endpoint.queue.length, 0);
});

test('malformed, oversized and excessive fragments are bounded', async () => {
  const messages = [];
  const endpoint = new Signaler({ transmit() {}, message: x => messages.push(x) });
  for (const raw of ['null', '[]', '{}', 'x'.repeat(901), '{', JSON.stringify({ v: 1, t: 'd', id: token(), i: 0, n: 65, b: 'AAAA' })])
    await endpoint.receive(1, raw);
  for (let i = 0; i < 20; i++) await endpoint.receive(1, JSON.stringify({ v: 1, t: 'd', id: token(), i: 0, n: 2, b: 'AAAA' }));
  assert.equal(endpoint.assemblies.size, 4);
  assert.equal(messages.length, 0);
});

test('fragment assembly is scoped by sender, not just message ID', async () => {
  const received = [];
  const endpoint = new Signaler({ transmit() {}, message: (peer, data) => received.push({ peer, data }) });
  const data = { data: Array.from({ length: 80 }, () => token()).join('') };
  const frames = await encode(data);
  await endpoint.receive(1, frames[0]);
  for (const raw of frames.slice(1)) await endpoint.receive(2, raw);
  assert.equal(received.length, 0);
  for (const raw of frames.slice(1)) await endpoint.receive(1, raw);
  assert.deepEqual(received, [{ peer: 1, data }]);
});

test('peer departure cancels queued traffic and incomplete messages', async () => {
  const endpoint = new Signaler({ transmit() {}, message() {} });
  const delivery = endpoint.send(7, { type: 'request', session: token() });
  const cancelled = assert.rejects(delivery, /left the channel/);
  await new Promise(resolve => setTimeout(resolve, 25));
  endpoint.removePeer(7); await cancelled;
  assert.equal(endpoint.queue.length, 0);
});

test('peer departure during compression cancels the later result', async () => {
  const endpoint = new Signaler({ transmit() {}, message() {} });
  const delivery = endpoint.send(7, { type: 'request', session: token() });
  endpoint.removePeer(7);
  await assert.rejects(delivery, /left the channel/);
  assert.equal(endpoint.queue.length, 0);
});

test('delivery eventually fails when the server drops every packet', async () => {
  const p = pair(() => true);
  const delivery = p.endpoints[0].send(1, { type: 'request', session: token() });
  const failed = assert.rejects(delivery, /timed out/);
  await new Promise(resolve => setTimeout(resolve, 25));
  await p.advance(100000); await failed;
  assert.equal(p.endpoints[0].pending.size, 0);
  assert.equal(p.endpoints[0].queue.length, 0);
});

test('presence broadcasts coalesce without one packet per participant', () => {
  const packets = [];
  const endpoint = new Signaler({ transmit: (peer, raw) => packets.push({ peer, raw }), message() {} });
  endpoint.announce(token()); endpoint.announce(''); endpoint.tick();
  assert.equal(packets.length, 1);
  assert.equal(packets[0].peer, null);
  assert.equal(JSON.parse(packets[0].raw).s, '');
});

test('presence carries temporary source state with its share session', async () => {
  const seen = [];
  const sender = new Signaler({ transmit() {}, message() {} });
  const viewer = new Signaler({ transmit() {}, message() {}, presence: (...state) => seen.push(state) });
  const session = token();
  sender.announce(session, 'minimized');
  await viewer.receive(5, sender.queue[0].raw);
  sender.announce(session);
  await viewer.receive(5, sender.queue[0].raw);
  sender.announce('', 'minimized');
  await viewer.receive(5, sender.queue[0].raw);
  assert.deepEqual(seen, [[5, session, 'minimized'], [5, session, ''], [5, '', '']]);
});

test('relay-only signaling accepts presence without processing peer offers', async () => {
  const seen = [];
  const endpoint = new Signaler({
    transmit() {}, message: () => assert.fail('Unexpected peer message'), acceptMessages: () => false,
    presence: (...state) => seen.push(state)
  });
  const session = token();
  await endpoint.receive(7, JSON.stringify({ v: 1, t: 'p', s: session }));
  for (const fragment of await encode({ type: 'request', session })) await endpoint.receive(7, fragment);
  assert.deepEqual(seen, [[7, session, '']]);
  assert.equal(endpoint.assemblies.size, 0);
  assert.equal(endpoint.queue.length, 0);
});

test('rejects messages over the decompressed signalling size limit', async () => {
  await assert.rejects(encode({ data: 'x'.repeat(40000) }), /exceeds limit/);
});
