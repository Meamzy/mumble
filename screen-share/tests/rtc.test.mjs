import test from 'node:test';
import assert from 'node:assert/strict';
import { createDescription, rtcSummary, monitorRelay, receivedVideo, videoEncoding } from '../web/rtc.mjs';

class GatheringPeer extends EventTarget {
  connectionState = 'new'; iceGatheringState = 'gathering'; iceConnectionState = 'new'; signalingState = 'stable';
  constructor(sdp = '') { super(); this.sdp = sdp; }
  async createOffer() { return {type:'offer', sdp:this.sdp}; }
  async setLocalDescription(description) { this.localDescription = description; }
}
test('an unreachable STUN endpoint does not discard an already collected public candidate', async () => {
  const peer = new GatheringPeer('v=0\r\na=candidate:1 1 udp 100 203.0.113.5 5000 typ srflx raddr 10.1.2.3 rport 5000\r\n');
  const description = await createDescription(peer, true, {timeoutMs: 20});
  assert.equal(description.type, 'offer'); assert.match(description.sdp, /typ srflx/);
});
test('gathering with no candidate fails instead of producing an unusable offer', async () => {
  await assert.rejects(createDescription(new GatheringPeer('v=0\r\n'), true, {timeoutMs:20}), /No network addresses/);
});
test('closing a connection interrupts gathering promptly', async () => {
  const peer = new GatheringPeer();
  const pending = createDescription(peer, true, {timeoutMs:1000});
  setImmediate(() => { peer.connectionState = 'closed'; peer.dispatchEvent(new Event('connectionstatechange')); });
  await assert.rejects(pending, /Connection closed/);
});
test('diagnostics report candidate types without addresses or ICE secrets', () => {
  const peer = new GatheringPeer();
  peer.localDescription = {type:'offer', sdp:'a=ice-pwd:secret-value\r\na=candidate:1 1 udp 100 203.0.113.5 5000 typ srflx\r\n'};
  const summary = rtcSummary(peer);
  assert.deepEqual(summary.localCandidateTypes, ['srflx']);
  assert.doesNotMatch(JSON.stringify(summary), /203\.0\.113|secret-value|ice-pwd/);
});

test('cancelling while gathering releases negotiation even if close dispatches no event', async () => {
  const peer = new GatheringPeer();
  const controller = new AbortController();
  const pending = createDescription(peer, true, { signal: controller.signal, progress: () => controller.abort() });
  await assert.rejects(pending, { name: 'AbortError' });
});

test('cancelling while creating an offer does not begin gathering', async () => {
  const peer = new GatheringPeer();
  const controller = new AbortController();
  peer.createOffer = async () => {
    controller.abort();
    return { type: 'offer', sdp: 'v=0' };
  };
  await assert.rejects(createDescription(peer, true, { signal: controller.signal }), { name: 'AbortError' });
  assert.equal(peer.localDescription, undefined);
});

test('relay setup and interruptions have deadlines and a recovered connection cancels its deadline', t => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const peer = new GatheringPeer();
  const controller = new AbortController();
  const events = [];
  monitorRelay(peer, controller.signal, {
    connected: () => events.push('connected'), interrupted: () => events.push('interrupted'), failed: () => events.push('failed')
  }, { setupMs: 30, recoveryMs: 10 });
  const change = state => { peer.connectionState = state; peer.dispatchEvent(new Event('connectionstatechange')); };
  change('connected');
  t.mock.timers.tick(100);
  change('disconnected');
  t.mock.timers.tick(9);
  change('connected');
  t.mock.timers.tick(100);
  assert.deepEqual(events, ['connected', 'interrupted', 'connected']);
  change('disconnected');
  t.mock.timers.tick(10);
  assert.equal(events.at(-1), 'failed');
  controller.abort();
  change('disconnected');
  t.mock.timers.tick(100);
  assert.equal(events.length, 5);
  const attempt = new AbortController();
  monitorRelay(new GatheringPeer(), attempt.signal, { failed: () => events.push('setup timeout') }, { setupMs: 30 });
  t.mock.timers.tick(30);
  assert.equal(events.at(-1), 'setup timeout');
  attempt.abort();
});

test('decoded-video metrics use observed intervals and ignore previous stream counters', () => {
  const initial = { id: 'one', timestamp: 1000, framesDecoded: 3, bytesReceived: 1200, framesPerSecond: 15 };
  const next = { ...initial, timestamp: 3000, framesDecoded: 63, bytesReceived: 201200, framesDropped: 2, freezeCount: 1 };
  const sample = receivedVideo(next, initial);
  assert.equal(sample.fps, 30);
  assert.equal(sample.bitrateKbps, 800);
  assert.equal(sample.framesDropped, 2);
  assert.equal(sample.freezeCount, 1);
  assert.equal(receivedVideo({ ...next, id: 'new' }, initial).bitrateKbps, null);
  assert.equal(receivedVideo(next, { ...initial, timestamp: 3000 }).bitrateKbps, null);
});

test('1080p relay has additional encoding headroom and direct viewers retain their upload budget', () => {
  assert.deepEqual(videoEncoding(720, true), { maxBitrate: 2500000, maxFramerate: 30 });
  assert.equal(videoEncoding(1080, false).maxBitrate, 2500000);
  assert.equal(videoEncoding(1080, true).maxBitrate, 4500000);
});
