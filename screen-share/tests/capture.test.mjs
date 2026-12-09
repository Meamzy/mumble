import test from 'node:test';
import assert from 'node:assert/strict';
import { setImmediate } from 'node:timers/promises';
import { captureAudioOptions, prepareVideo, screenShareSize, selectCaptureAudio } from '../web/capture.mjs';

function audioTrack(label, readyState = 'live') {
  return { label, readyState, stop() { this.readyState = 'ended'; } };
}

test('application audio stops the system fallback before publishing a window', () => {
  const fallback = audioTrack('System Audio');
  assert.deepEqual(captureAudioOptions('application'), { audio: true, systemAudio: 'exclude', windowAudio: 'window' });
  assert.deepEqual(selectCaptureAudio([fallback], 'window', 'application'), {
    track: null, returned: ['system'], published: 'none'
  });
  assert.equal(fallback.readyState, 'ended');
});

test('application audio keeps one verified window track and rejects other audio sources', () => {
  const system = audioTrack('System Audio');
  const application = audioTrack('Application Audio');
  const unknown = audioTrack('Other audio');
  assert.deepEqual(selectCaptureAudio([system, application, unknown], 'window', 'application'), {
    track: application, returned: ['system', 'application', 'unknown'], published: 'application'
  });
  assert.equal(application.readyState, 'live');
  assert.equal(system.readyState, 'ended');
  assert.equal(unknown.readyState, 'ended');
  assert.equal(selectCaptureAudio([application], 'monitor', 'application').track, null);
  assert.equal(application.readyState, 'ended');
});

test('system audio is explicit and off stops every returned track', () => {
  const system = audioTrack('System Audio');
  assert.deepEqual(captureAudioOptions('system'), { audio: true, systemAudio: 'include', windowAudio: 'system' });
  assert.equal(selectCaptureAudio([system], 'monitor', 'system').track, system);
  assert.deepEqual(captureAudioOptions('off'), { audio: false, systemAudio: 'exclude', windowAudio: 'exclude' });
  assert.equal(selectCaptureAudio([system], 'monitor', 'off').track, null);
  assert.equal(system.readyState, 'ended');
});

test('capture limits preserve the full source within both preset dimensions', () => {
  assert.deepEqual(screenShareSize(1920, 2092, 1080), [990, 1080]);
  assert.deepEqual(screenShareSize(3440, 1440, 1080), [1920, 802]);
  assert.deepEqual(screenShareSize(3840, 2160, 1440), [2560, 1440]);
  assert.deepEqual(screenShareSize(854, 480, 480), [854, 480]);
  assert.deepEqual(screenShareSize(641, 359, 1080), [640, 358]);
  assert.deepEqual(screenShareSize(640, 360, 720), [640, 360]);
});

function mockCapture(t, displaySurface = 'monitor') {
  let input;
  const output = [];
  const mocks = {
    MediaStreamTrackProcessor: class {
      readable = new ReadableStream({ start(controller) { input = controller; } });
    },
    MediaStreamTrackGenerator: class extends EventTarget {
      writable = new WritableStream({
        write(frame) { output.push([frame.timestamp, frame.displayWidth, frame.displayHeight]); }
      });
      stop() {}
    },
    VideoFrame: class {
      constructor(frame, options) { this.timestamp = frame.timestamp; Object.assign(this, options); }
      close() {}
    }
  };
  for (const [name, implementation] of Object.entries(mocks)) {
    const descriptor = Object.getOwnPropertyDescriptor(globalThis, name);
    Object.defineProperty(globalThis, name, { value: implementation, configurable: true });
    t.after(() => {
      if (descriptor) Object.defineProperty(globalThis, name, descriptor);
      else delete globalThis[name];
    });
  }
  const source = new EventTarget();
  source.getSettings = () => ({ displaySurface });
  source.label = 'Capture test source';
  async function push(timestamp, width = 2560, height = 1440) {
    await new Promise(resolve => input.enqueue({
      timestamp, visibleRect: { x: 0, y: 0, width, height },
      displayWidth: width, displayHeight: height, close: resolve
    }));
  }
  return { source, push, output };
}

test('live capture changes caps and samples source timestamps across rate and mute transitions', async t => {
  const { source, push, output } = mockCapture(t);
  const starting = prepareVideo(source, { height: 1080, fps: 24 });
  await push(0);
  const prepared = await starting;
  t.after(() => prepared.close());
  for (let n = 1; n < 600; ++n) await push(Math.round(n * 1_000_000 / 60));
  assert.equal(output.length, 240);
  assert.deepEqual(output[0], [0, 1920, 1080]);

  prepared.setLimits({ height: 720, fps: 30 });
  const before = output.length;
  for (let n = 0; n < 120; ++n) {
    const jitter = n % 2 ? 1100 : 0;
    await push(10_000_000 + Math.round(n * 1_000_000 / 30) + jitter);
  }
  assert.equal(output.length - before, 120);
  assert.deepEqual(output[before], [10_000_000, 1280, 720]);
  const last = output.at(-1)[0];
  await push(last);
  assert.equal(output.length, before + 120);

  source.muted = true;
  source.dispatchEvent(new Event('mute'));
  await push(last + 100);
  assert.equal(output.length, before + 120);
  source.muted = false;
  source.dispatchEvent(new Event('unmute'));
  await push(last + 200);
  assert.equal(output.at(-1)[0], last + 200);

  prepared.setLimits({ fps: 60 });
  const restored = output.length;
  for (let n = 0; n < 60; ++n) await push(20_000_000 + Math.round(n * 1_000_000 / 60));
  assert.equal(output.length - restored, 60);
  assert.throws(() => prepared.setLimits({ fps: 15 }), RangeError);
});

test('a persistent window crop mismatch is reported until a verified frame is written', async t => {
  const { source, push, output } = mockCapture(t, 'window');
  let now = 0;
  let geometry = { identity: 'same-window', visible: [2560, 1440, 0, 0, 0, 0] };
  const states = [];
  t.mock.method(performance, 'now', () => now);
  t.mock.timers.enable({ apis: ['setInterval', 'setTimeout'] });
  async function advance(ms) {
    now += ms;
    t.mock.timers.tick(ms);
    await setImmediate();
  }
  const starting = prepareVideo(source, {
    getWindowGeometry: () => geometry,
    onSourceState: state => states.push({ state, frames: output.length })
  });
  await setImmediate();
  await push(0);
  const prepared = await starting;
  t.after(() => prepared.close());
  assert.deepEqual(output, [[0, 1920, 1080]]);

  await advance(1000);
  assert.deepEqual(states, [], 'An unchanged window may go quiet.');
  await push(1_000_000, 1280, 720);
  await advance(500);
  await push(1_500_000, 1280, 720);
  assert.deepEqual(states, [], 'Allow a transient mismatch while the window resizes.');

  await advance(500);
  await push(2_000_000, 1280, 720);
  assert.deepEqual(states, [{ state: 'unavailable', frames: 1 }]);
  await advance(500);
  await push(2_500_000, 1280, 720);
  assert.equal(states.length, 1, 'Do not repeat the unavailable state.');

  geometry = { ...geometry, visible: [1280, 720, 0, 0, 0, 0] };
  await advance(500);
  assert.equal(states.length, 1, 'A verified crop alone does not resume video.');
  await push(3_000_000, 1280, 720);
  assert.deepEqual(output.at(-1), [3_000_000, 1280, 720]);
  assert.deepEqual(states.at(-1), { state: '', frames: 2 });
});
