import test from 'node:test';
import assert from 'node:assert/strict';
import { prepareVideo, screenShareSize } from '../web/capture.mjs';

test('capture limits preserve the full source within both preset dimensions', () => {
  assert.deepEqual(screenShareSize(1920, 2092, 1080), [990, 1080]);
  assert.deepEqual(screenShareSize(3440, 1440, 1080), [1920, 802]);
  assert.deepEqual(screenShareSize(3840, 2160, 1440), [2560, 1440]);
  assert.deepEqual(screenShareSize(854, 480, 480), [854, 480]);
  assert.deepEqual(screenShareSize(641, 359, 1080), [640, 358]);
  assert.deepEqual(screenShareSize(640, 360, 720), [640, 360]);
});

test('live capture changes caps and samples source timestamps across rate and mute transitions', async t => {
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
  source.getSettings = () => ({ displaySurface: 'monitor' });
  async function push(timestamp) {
    await new Promise(resolve => input.enqueue({
      timestamp, visibleRect: { x: 0, y: 0, width: 2560, height: 1440 },
      displayWidth: 2560, displayHeight: 1440, close: resolve
    }));
  }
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
