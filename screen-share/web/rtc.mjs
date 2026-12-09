export function candidateTypes(sdp = '') {
  return [...new Set([...sdp.matchAll(/^a=candidate:[^\r\n]*\btyp\s+(host|srflx|prflx|relay)\b/gm)].map(match => match[1]))];
}
export function hasTurn(config = {}) {
  return (config.iceServers || []).some(server => (Array.isArray(server?.urls) ? server.urls : [server?.urls])
    .some(url => typeof url === 'string' && /^turns?:/i.test(url)));
}
export function rtcSummary(pc) {
  if (!pc) return { connection: 'not created' };
  return { connection: pc.connectionState, ice: pc.iceConnectionState, gathering: pc.iceGatheringState,
    signaling: pc.signalingState, localDescription: pc.localDescription?.type || null,
    remoteDescription: pc.remoteDescription?.type || null,
    localCandidateTypes: candidateTypes(pc.localDescription?.sdp), remoteCandidateTypes: candidateTypes(pc.remoteDescription?.sdp) };
}
export async function createDescription(pc, offer, { timeoutMs = 20000, progress = () => {}, signal } = {}) {
  signal?.throwIfAborted();
  const description = offer ? await pc.createOffer() : await pc.createAnswer();
  signal?.throwIfAborted();
  await pc.setLocalDescription(description);
  signal?.throwIfAborted();
  if (pc.iceGatheringState !== 'complete') await new Promise((resolve, reject) => {
    const cleanup = () => {
      clearTimeout(timer);
      signal?.removeEventListener('abort', aborted);
      pc.removeEventListener('icegatheringstatechange', changed);
      pc.removeEventListener('connectionstatechange', closed);
    };
    const aborted = () => { cleanup(); reject(signal.reason); };
    const changed = () => { if (pc.iceGatheringState === 'complete') { cleanup(); resolve(); } };
    const closed = () => { if (pc.connectionState === 'closed') { cleanup(); reject(new Error('Connection closed')); } };
    const timer = setTimeout(() => {
      cleanup();
      // One unreachable STUN server must not discard addresses collected from
      // another server. The full SDP snapshot contains all candidates available now.
      if (candidateTypes(pc.localDescription?.sdp).length) { progress('gathering deadline; using collected candidates'); resolve(); }
      else reject(new Error('No network addresses were gathered. Check the client firewall and STUN/TURN access.'));
    }, timeoutMs);
    pc.addEventListener('icegatheringstatechange', changed);
    pc.addEventListener('connectionstatechange', closed);
    signal?.addEventListener('abort', aborted, { once: true });
    progress('gathering network addresses'); changed(); closed();
  });
  if (pc.connectionState === 'closed' || !pc.localDescription) throw new Error('Connection closed');
  return { type: pc.localDescription.type, sdp: pc.localDescription.sdp };
}
// A transient ICE disconnect can recover with the existing SDP and tracks.
// Bound both initial connection setup and the grace period after an interruption.
export function monitorRelay(pc, signal, { connected, interrupted, failed }, { setupMs = 30000, recoveryMs = 15000 } = {}) {
  if (signal.aborted) return;
  let deadline = setTimeout(failed, setupMs);
  signal.addEventListener('abort', () => clearTimeout(deadline), { once: true });
  pc.addEventListener('connectionstatechange', () => {
    switch (pc.connectionState) {
      case 'connected':
        clearTimeout(deadline);
        connected();
        break;
      case 'disconnected':
        clearTimeout(deadline);
        deadline = setTimeout(failed, recoveryMs);
        interrupted();
        break;
      case 'failed':
      case 'closed':
        clearTimeout(deadline);
        failed();
        break;
    }
  }, { signal });
}

export function videoEncoding(height, relay, fps = 30) {
  const baseline = height <= 480 ? 1500000 : !relay || height <= 720 ? 2500000 : height <= 1080 ? 4500000 : 6000000;
  return { maxBitrate: Math.min(8000000, baseline * (fps === 60 ? 1.5 : 1)), maxFramerate: fps };
}

export function receivedVideo(stat, previous) {
  const elapsed = previous?.id === stat.id ? (stat.timestamp - previous.timestamp) / 1000 : 0;
  const rate = (name, factor) => {
    const delta = stat[name] - previous?.[name];
    return elapsed > 0 && Number.isFinite(delta) && delta >= 0 ? Math.round(delta * factor / elapsed) : null;
  };
  return { width: stat.frameWidth, height: stat.frameHeight,
    fps: rate('framesDecoded', 1) ?? (Number.isFinite(stat.framesPerSecond) ? Math.round(stat.framesPerSecond) : null),
    bitrateKbps: rate('bytesReceived', 0.008), framesDecoded: stat.framesDecoded,
    framesDropped: stat.framesDropped, freezeCount: stat.freezeCount, freezeSeconds: stat.totalFreezesDuration,
    packetsLost: stat.packetsLost, jitterMs: Number.isFinite(stat.jitter) ? Math.round(stat.jitter * 1000) : undefined };
}
export function setupFailure(entry, config) {
  if (!entry.requestAcknowledged) return 'The screen request was not acknowledged through Mumble. Check that the sharer is still connected with the plugin enabled.';
  if (!entry.pc) return 'The sharer acknowledged the request but has not sent a connection offer. Check the sharer’s plugin for an error.';
  if (!entry.answerAcknowledged) return 'Connection setup did not finish through Mumble. Check the connection details on both clients.';
  return hasTurn(config)
    ? 'No video path connected. Check the configured TURN service, credentials and client network access.'
    : 'The connection messages were exchanged, but no direct video path connected. These networks may require a separate TURN relay; the Mumble server can stay unchanged.';
}
