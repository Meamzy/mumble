const RECT_TOLERANCE = 2;
const GEOMETRY_STALL_MS = 500;
const WIDTH_LIMITS = new Map([[480, 854], [720, 1280], [1080, 1920], [1440, 2560]]);
const FPS_LIMITS = new Set([24, 30, 60]);
const AUDIO_SOURCE = new Map([['Application Audio', 'application'], ['System Audio', 'system'], ['Tab audio', 'tab']]);

export function captureAudioOptions(mode) {
  return {
    audio: mode === 'application' || mode === 'system',
    systemAudio: mode === 'system' ? 'include' : 'exclude',
    windowAudio: mode === 'application' ? 'window' : mode === 'system' ? 'system' : 'exclude'
  };
}

export function selectCaptureAudio(tracks, displaySurface, mode) {
  const sources = tracks.map(track => ({ track, scope: AUDIO_SOURCE.get(track.label) ?? 'unknown' }));
  // WebView2 can return system loopback for a window even when window audio was requested.
  const selected = sources.find(({ track, scope }) => track.readyState === 'live' &&
    (mode === 'system' || (mode === 'application' && displaySurface === 'window' && scope === 'application')));
  for (const { track } of sources) {
    if (track !== selected?.track) track.stop();
  }
  return {
    track: selected?.track ?? null,
    returned: sources.map(({ scope }) => scope),
    published: selected?.scope ?? 'none'
  };
}

export function screenShareSize(width, height, maxHeight) {
  const maxWidth = WIDTH_LIMITS.get(maxHeight);
  if (!maxWidth || !Number.isFinite(width) || !Number.isFinite(height) || width < 2 || height < 2) {
    throw new RangeError('Invalid capture size.');
  }
  const even = value => Math.max(2, 2 * Math.floor(value / 2));
  if (width <= maxWidth && height <= maxHeight) return [even(width), even(height)];
  if (width * maxHeight > height * maxWidth) return [maxWidth, even(height * maxWidth / width)];
  return [even(width * maxHeight / height), maxHeight];
}

function captureBounds(geometry, rect) {
  if (!geometry) return undefined;
  const candidates = [geometry.visible, geometry.outer,
    Array.isArray(geometry.client) ? [...geometry.client, 0, 0, 0, 0] : null];
  let region;
  for (const candidate of candidates) {
    if (!Array.isArray(candidate) || candidate.length !== 6 || !candidate.every(Number.isFinite)) continue;
    const [width, height, left, top, right, bottom] = candidate;
    if (width <= 0 || height <= 0 || Math.min(left, top, right, bottom) < 0 ||
        left + right >= width || top + bottom >= height) continue;
    const absoluteError = Math.abs(rect.width - width) + Math.abs(rect.height - height);
    if (absoluteError > RECT_TOLERANCE) continue;
    const client = clientRect(candidate, rect);
    if (!client) return undefined;
    if (!region || region === rect) { region = client; continue; }
    if (client === rect) continue;
    // Both Windows frame measurements can match after rounding. Keep only the
    // client pixels common to the plausible measurements.
    const x = Math.max(region.x, client.x);
    const y = Math.max(region.y, client.y);
    const endX = Math.min(region.x + region.width, client.x + client.width);
    const endY = Math.min(region.y + region.height, client.y + client.height);
    if (endX <= x || endY <= y) return undefined;
    region = { x, y, width: endX - x, height: endY - y };
  }
  if (region) return region;
  const candidate = paddedWindowBounds(geometry, rect);
  return candidate ? clientRect(candidate, rect) : undefined;
}

function clientRect(candidate, rect) {
  const [width, height, left, top, right, bottom] = candidate;
  if (!left && !top && !right && !bottom) return rect;
  // Align inwards for subsampled video without exposing pixels outside the client area.
  const inward = value => 2 * Math.ceil(value / 2);
  const x = inward(rect.x + rect.width * left / width);
  const y = inward(rect.y + rect.height * top / height);
  const xEnd = 2 * Math.floor((rect.x + rect.width * (1 - right / width)) / 2);
  const yEnd = 2 * Math.floor((rect.y + rect.height * (1 - bottom / height)) / 2);
  return xEnd > x && yEnd > y ? { x, y, width: xEnd - x, height: yEnd - y } : undefined;
}

function paddedWindowBounds({visible, outer, client}, rect) {
  if (!visible || !outer || !client) return undefined;
  const [width, height] = [rect.width, rect.height];
  const inRange = (value, min, max) => value >= min - RECT_TOLERANCE && value <= max + RECT_TOLERANCE;
  if (!inRange(width, visible[0], outer[0]) || !inRange(height, visible[1], outer[1]) ||
      visible[2] !== visible[4] || outer[2] !== outer[4] || visible[3] !== outer[3]) return undefined;
  // Windows capture can retain some invisible resize padding on each side.
  // Use the common caption height and the known, horizontally centered client rectangle.
  const side = (width - client[0]) / 2;
  const top = visible[3];
  const bottom = height - top - client[1];
  if (side < 0 || bottom < 0) return undefined;
  return [width, height, side, top, side, bottom];
}

function cancelIfAborted(signal) {
  if (signal?.aborted) throw signal.reason ?? new DOMException('Capture was cancelled.', 'AbortError');
}

export async function prepareVideo(sourceTrack, { getWindowGeometry, onSourceState, signal, height = 1080, fps = 30 } = {}) {
  cancelIfAborted(signal);
  let maxHeight, maxFps, interval, nextFrameAt, lastFrameAt, output;
  function resetCadence() { nextFrameAt = lastFrameAt = undefined; }
  function setLimits({ height: newHeight = maxHeight, fps: newFps = maxFps }) {
    if (!WIDTH_LIMITS.has(newHeight) || !FPS_LIMITS.has(newFps)) throw new RangeError('Invalid video limits.');
    if (newHeight === maxHeight && newFps === maxFps) return;
    maxHeight = newHeight;
    maxFps = newFps;
    interval = 1_000_000 / newFps; // VideoFrame timestamps are microseconds.
    output = undefined;
    resetCadence();
  }
  setLimits({ height, fps });

  function due(timestamp) {
    if (!Number.isFinite(timestamp) || timestamp === lastFrameAt) return false;
    if (nextFrameAt === undefined || timestamp < lastFrameAt || timestamp >= nextFrameAt + interval) {
      // Start a new sampling schedule after an idle or restarted source.
      nextFrameAt = timestamp + interval;
    } else {
      // Keep fractional deadlines on the source timeline. Snapping each deadline
      // to the last delivered frame would turn a 60 Hz input capped at 24 into 20 Hz.
      const tolerance = Math.min(4000, interval / 5);
      if (timestamp + tolerance < nextFrameAt || timestamp - lastFrameAt + 1 < interval / 2) return false;
      nextFrameAt += interval;
    }
    lastFrameAt = timestamp;
    return true;
  }
  if (typeof MediaStreamTrackProcessor !== 'function' || typeof MediaStreamTrackGenerator !== 'function' ||
      typeof VideoFrame !== 'function') {
    throw new Error('Update the Microsoft Edge WebView2 Runtime to share a window or display at this video size.');
  }

  const settings = sourceTrack.getSettings();
  if (!['window', 'monitor', 'browser'].includes(settings.displaySurface)) {
    throw new Error('Could not verify the capture source. Choose the window or display again.');
  }
  const isWindow = settings.displaySurface === 'window';
  const chooseAgain = isWindow
    ? 'Could not identify the window’s client area. Choose the window again, or select its entire screen in the picker.'
    : 'No video frames arrived. Keep the source visible and choose the display again.';
  if (isWindow && typeof getWindowGeometry !== 'function') throw new Error(chooseAgain);
  const windowLabel = isWindow ? sourceTrack.label : '';
  let closed = false;
  let geometry = null;
  let geometryPending;
  let geometryPoll;
  let geometryRevision = 0;
  let windowIdentity;
  let sourceChanged = false;
  let lastGeometryRequest = -Infinity;
  let windowState = '';
  let muted = sourceTrack.muted;
  let blockedBy = '';
  let interruption = 0;
  let reportedState = '';
  let geometryMismatchSince;

  function reportSourceState(state) {
    if (reportedState === state) return;
    reportedState = state;
    onSourceState?.(state);
  }
  function checkSourceState() {
    const state = windowState || (muted ? 'unavailable' : '');
    if (blockedBy === state) return;
    blockedBy = state;
    geometryMismatchSince = undefined;
    resetCadence();
    if (state) {
      ++interruption;
      reportSourceState(state);
    }
  }
  function updateMute() {
    muted = sourceTrack.muted;
    checkSourceState();
  }
  function updateWindowGeometry(result) {
    if (closed) return;
    const identity = typeof result?.identity === 'string' ? result.identity : '';
    if (sourceTrack.label !== windowLabel || (identity && windowIdentity && identity !== windowIdentity)) sourceChanged = true;
    if (identity && !windowIdentity) windowIdentity = identity;
    const sameWindow = !sourceChanged && !!identity;
    geometry = sameWindow && !result.state ? result : null;
    windowState = sameWindow && result.state === 'minimized' ? 'minimized' : geometry ? '' : 'unavailable';
    checkSourceState();
  }
  const refreshGeometry = () => {
    if (!isWindow || closed || geometryPending || performance.now() - lastGeometryRequest < 250) return;
    lastGeometryRequest = performance.now();
    const revision = geometryRevision;
    let deadline;
    geometryPending = Promise.race([
      Promise.resolve().then(() => getWindowGeometry(windowLabel)),
      new Promise(resolve => { deadline = setTimeout(() => resolve(null), 650); })
    ]).catch(() => null).then(result => {
      if (geometryRevision === revision) updateWindowGeometry(result);
    }).finally(() => {
      clearTimeout(deadline);
      geometryPending = undefined;
    });
  };

  const processor = new MediaStreamTrackProcessor({ track: sourceTrack, maxBufferSize: 1 });
  const track = new MediaStreamTrackGenerator({ kind: 'video' });
  const reader = processor.readable.getReader();
  const writer = track.writable.getWriter();
  let cropped = false;
  let lastVisible;
  let lastGeometry;
  let region;
  let delivered = false;
  let startupResolve;
  let startupReject;
  const started = new Promise((resolve, reject) => { startupResolve = resolve; startupReject = reject; });
  const startupTimer = setTimeout(() => {
    finishStartup(new Error(chooseAgain));
    close();
  }, 4000);
  function finishStartup(error) {
    if (!startupResolve) return;
    clearTimeout(startupTimer);
    if (error) startupReject(error);
    else startupResolve();
    startupResolve = startupReject = undefined;
  }
  const close = () => {
    if (closed) return;
    closed = true;
    clearInterval(geometryPoll);
    finishStartup(signal?.aborted
      ? signal.reason ?? new DOMException('Capture was cancelled.', 'AbortError') : new Error(chooseAgain));
    sourceTrack.removeEventListener('ended', close);
    sourceTrack.removeEventListener('mute', updateMute);
    sourceTrack.removeEventListener('unmute', updateMute);
    signal?.removeEventListener('abort', close);
    track.stop();
    void reader.cancel().catch(() => {});
    void writer.abort().catch(() => {});
  };
  sourceTrack.addEventListener('ended', close, { once: true });
  sourceTrack.addEventListener('mute', updateMute);
  sourceTrack.addEventListener('unmute', updateMute);
  signal?.addEventListener('abort', close, { once: true });
  if (signal?.aborted || sourceTrack.readyState === 'ended') {
    close();
  } else {
    checkSourceState();
    if (isWindow && !closed) {
      refreshGeometry();
      geometryPoll = setInterval(refreshGeometry, 500);
    }
  }

  async function deliverFrames() {
    try {
      while (!closed) {
        const { value: frame, done } = await reader.read();
        if (done) break;
        let outputFrame;
        try {
          if (closed || blockedBy) continue;
          const visible = frame.visibleRect;
          if (visible.width <= 2 || visible.height <= 2) { resetCadence(); refreshGeometry(); continue; }
          const resized = !lastVisible || visible.x !== lastVisible.x || visible.y !== lastVisible.y ||
            visible.width !== lastVisible.width || visible.height !== lastVisible.height;
          if (isWindow && resized && lastVisible) {
            // A response for the old frame dimensions cannot verify the new crop.
            geometry = null;
            ++geometryRevision;
          }
          if (resized) refreshGeometry();
          if (resized || geometry !== lastGeometry) {
            lastVisible = visible;
            lastGeometry = geometry;
            region = isWindow ? captureBounds(geometry, visible) : visible;
            cropped = !!region && region !== visible;
            output = undefined;
          }
          if (!region) {
            // A resize temporarily invalidates geometry. Report only a sustained
            // mismatch with real incoming frames and a measured window.
            if (delivered && geometry) {
              const now = performance.now();
              geometryMismatchSince ??= now;
              if (now - geometryMismatchSince >= GEOMETRY_STALL_MS) reportSourceState('unavailable');
            }
            resetCadence();
            refreshGeometry();
            continue;
          }
          geometryMismatchSince = undefined;
          if (!due(frame.timestamp)) continue;
          output ??= screenShareSize(region.width, region.height, maxHeight);
          const [width, height] = output;
          if (cropped || frame.displayWidth !== width || frame.displayHeight !== height) {
            // Chromium applies the visible rectangle and display size on the media path.
            // A canvas round trip would convert the frame to RGB and paint it on the UI thread.
            const options = { displayWidth: width, displayHeight: height };
            if (cropped) options.visibleRect = region;
            outputFrame = new VideoFrame(frame, options);
          }
          const currentInterruption = interruption;
          await writer.write(outputFrame ?? frame);
          if (reportedState && !closed && !blockedBy && interruption === currentInterruption) reportSourceState('');
          delivered = true;
          finishStartup();
        } finally {
          outputFrame?.close();
          frame.close();
        }
      }
    } catch (error) {
      finishStartup(error);
    } finally {
      const unexpectedEnd = delivered && !closed;
      close();
      reader.releaseLock();
      writer.releaseLock();
      if (unexpectedEnd) track.dispatchEvent(new Event('ended'));
    }
  }
  void deliverFrames().catch(() => {});
  await started;
  cancelIfAborted(signal);
  return { track, close, setLimits, get cropped() { return cropped; } };
}
