// Controls for a live MediaStream: volume and full screen, without file playback.
export class LivePlayer {
  constructor({ video, section, mute, volume, volumeMenu, menuVolume, volumeValue, audio, level, fullscreen, enableVideo, translate = text => text, label, startMuted = false, report, requestHostFullscreen }) {
    Object.assign(this, { video, section, mute, volume, volumeMenu, menuVolume, volumeValue, audio, level, fullscreen, enableVideo, translate, label, report, requestHostFullscreen });
    this.events = new AbortController();
    const scoped = { signal: this.events.signal };
    this.rememberAudio = !startMuted;
    this.hostFullscreen = false;
    this.hostFullscreenAvailable = false;
    this.showingFullscreen = false;
    this.userMuted = false;
    this.audioBlocked = false;
    this.videoBlocked = false;
    this.playAttempt = 0;
    this.controlsTimeout = null;
    this.heldPicture = section.querySelector('[data-part="held-picture"]');
    this.heldFrame = section.querySelector('[data-part="held-frame"]');
    this.sourceStatus = section.querySelector('[data-part="source-status"]');
    this.frameStream = null;
    this.firstFrameCallback = null;
    this.framePresented = false;
    this.sourceSuspended = '';
    this.lastVolume = 80;
    try {
      const saved = JSON.parse(localStorage.getItem('mumble-screenshare.volume'));
      if (saved && Number.isFinite(saved.volume)) volume.value = String(Math.max(0, Math.min(100, saved.volume)));
      this.userMuted = saved?.muted === true;
    } catch { /* Use the default volume. */ }
    if (startMuted) this.userMuted = true;
    video.volume = Number(volume.value) / 100;
    if (video.volume > 0) this.lastVolume = Number(volume.value);
    video.muted = this.userMuted;
    mute.addEventListener('click', () => {
      if (this.audioBlocked) {
        void this.play({ retryAudio: true });
        return;
      }
      if (this.userMuted || video.volume === 0) {
        this.userMuted = false;
        if (video.volume === 0) { volume.value = String(this.lastVolume); video.volume = this.lastVolume / 100; }
      } else this.userMuted = true;
      this.save(); void this.play(); this.sync();
    });
    const changeVolume = event => {
      volume.value = event.target.value;
      video.volume = Number(volume.value) / 100;
      if (video.volume > 0) { this.lastVolume = Number(volume.value); this.userMuted = false; }
      this.save(); void this.play({ retryAudio: true }); this.sync();
    };
    volume.addEventListener('input', changeVolume);
    menuVolume.addEventListener('input', changeVolume);
    fullscreen.addEventListener('click', () => void this.toggleFullscreen());
    video.addEventListener('dblclick', () => void this.toggleFullscreen());
    for (const event of ['loadedmetadata', 'emptied', 'resize']) video.addEventListener(event, () => this.sync());
    video.addEventListener('emptied', () => {
      if (!video.srcObject || video.srcObject !== this.frameStream) this.discardHeldFrame();
    });
    window.addEventListener('pagehide', () => this.discardHeldFrame(), scoped);
    if (!video.requestVideoFrameCallback) {
      video.addEventListener('loadeddata', () => { this.framePresented = this.frameStream === video.srcObject; });
    }
    video.addEventListener('contextmenu', event => {
      event.preventDefault();
      this.openVolumeMenu(event.clientX, event.clientY);
    });
    video.addEventListener('keydown', event => {
      if (event.key === 'ContextMenu' || (event.shiftKey && event.key === 'F10')) {
        event.preventDefault(); this.openVolumeMenu();
      }
    });
    document.addEventListener('pointerdown', event => {
      if (!volumeMenu.contains(event.target)) volumeMenu.hidden = true;
    }, scoped);
    volumeMenu.addEventListener('focusout', event => {
      if (!volumeMenu.contains(event.relatedTarget)) volumeMenu.hidden = true;
    });
    window.addEventListener('resize', () => {
      if (!volumeMenu.hidden) { volumeMenu.hidden = true; video.focus({ preventScroll: true }); }
    }, scoped);
    for (const event of ['pointermove', 'pointerdown', 'keydown', 'focusin']) {
      section.addEventListener(event, () => { if (this.isFullscreen()) this.showControls(); });
    }
    // Media keys or host behavior must not leave a frozen frame looking live.
    video.addEventListener('pause', () => { if (video.srcObject?.active && !this.videoBlocked) void this.play(); });
    enableVideo.addEventListener('click', () => { this.videoBlocked = false; void this.play({ retryAudio: true }); });
    document.addEventListener('fullscreenchange', () => this.fullscreenChanged(), scoped);
    document.addEventListener('keydown', event => {
      if (event.key !== 'Escape' || event.defaultPrevented) return;
      if (!volumeMenu.hidden) { event.preventDefault(); volumeMenu.hidden = true; video.focus(); }
      else if (this.hostFullscreen) { event.preventDefault(); this.requestHostFullscreen(false); }
    }, scoped);
    this.sync();
  }
  openVolumeMenu(x, y) {
    if (!this.video.srcObject) return;
    const menu = this.volumeMenu;
    menu.hidden = false;
    const bounds = menu.offsetParent.getBoundingClientRect();
    const left = x === undefined ? 12 : x - bounds.left;
    const top = y === undefined ? 12 : y - bounds.top;
    menu.style.left = `${Math.max(4, Math.min(left, bounds.width - menu.offsetWidth - 4))}px`;
    menu.style.top = `${Math.max(4, Math.min(top, bounds.height - menu.offsetHeight - 4))}px`;
    (this.menuVolume.disabled ? menu : this.menuVolume).focus({ preventScroll: true });
  }
  isFullscreen() { return this.hostFullscreen || document.fullscreenElement === this.section; }
  showControls() {
    this.section.classList.remove('controls-idle');
    clearTimeout(this.controlsTimeout);
    this.controlsTimeout = setTimeout(() => this.section.classList.add('controls-idle'), 2500);
  }
  fullscreenChanged() {
    const enabled = this.isFullscreen();
    if (enabled === this.showingFullscreen) return;
    this.showingFullscreen = enabled;
    this.volumeMenu.hidden = true;
    this.section.classList.toggle('fullscreen', enabled);
    if (enabled) {
      this.video.focus({ preventScroll: true });
      this.showControls();
    } else {
      clearTimeout(this.controlsTimeout);
      this.section.classList.remove('controls-idle');
      if (this.video.srcObject) this.fullscreen.focus({ preventScroll: true });
    }
    this.sync();
  }
  save() {
    if (!this.rememberAudio) return;
    try { localStorage.setItem('mumble-screenshare.volume', JSON.stringify({ volume: Number(this.volume.value), muted: this.userMuted })); } catch { /* Optional preference. */ }
  }
  hasAudio() { return this.video.srcObject?.getAudioTracks().some(track => track.readyState === 'live') || false; }
  observeFirstFrame(stream) {
    if (stream === this.frameStream) return;
    if (this.firstFrameCallback !== null) this.video.cancelVideoFrameCallback(this.firstFrameCallback);
    if (this.frameStream && stream) this.setSourceSuspended('');
    this.frameStream = stream;
    this.firstFrameCallback = null;
    this.framePresented = false;
    if (stream && this.video.requestVideoFrameCallback) {
      this.firstFrameCallback = this.video.requestVideoFrameCallback(() => {
        if (this.frameStream === stream) {
          this.framePresented = true;
          this.firstFrameCallback = null;
        }
      });
    }
  }
  discardHeldFrame() {
    this.heldFrame.hidden = true;
    if (this.heldFrame.width || this.heldFrame.height) this.heldFrame.width = this.heldFrame.height = 0;
  }
  setSourceSuspended(reason) {
    if (reason !== 'minimized' && reason !== 'unavailable') reason = '';
    if (reason === this.sourceSuspended) return;
    const video = this.video;
    const canvas = this.heldFrame;
    if (reason && !this.sourceSuspended && this.framePresented && this.frameStream === video.srcObject &&
        video.readyState >= video.HAVE_CURRENT_DATA && video.videoWidth && video.videoHeight) {
      // Draw once at the transition and store only the softened thumbnail.
      const scale = Math.min(1, 480 / Math.max(video.videoWidth, video.videoHeight));
      canvas.width = Math.max(1, Math.round(video.videoWidth * scale));
      canvas.height = Math.max(1, Math.round(video.videoHeight * scale));
      try {
        const context = canvas.getContext('2d', { alpha: false });
        if (context && 'filter' in context) {
          context.filter = 'blur(5px)';
          context.drawImage(video, 0, 0, canvas.width, canvas.height);
          canvas.hidden = false;
        }
      } catch { /* The decoder can lose its current frame during a source change. */ }
      if (canvas.hidden) this.discardHeldFrame();
    }
    if (!reason) this.discardHeldFrame();
    this.heldPicture.hidden = !reason;
    this.sourceSuspended = reason;
    this.syncSourceStatus();
  }
  syncSourceStatus() {
    const text = this.translate(this.sourceSuspended === 'minimized' ? 'Shared window is minimized'
      : this.sourceSuspended === 'unavailable' ? 'Shared picture is unavailable' : '');
    if (this.sourceStatus.textContent !== text) this.sourceStatus.textContent = text;
  }
  sync() {
    this.syncSourceStatus();
    const sound = this.hasAudio();
    const muted = this.userMuted || this.video.volume === 0;
    this.audio.textContent = this.translate(sound ? (this.audioBlocked ? 'Audio blocked' : muted ? 'Audio muted' : 'Audio') : 'No audio');
    const muteLabel = this.translate(this.audioBlocked ? 'Enable audio' : muted ? 'Unmute stream' : 'Mute stream');
    this.mute.querySelector('span').textContent = muteLabel;
    this.mute.setAttribute('aria-label', this.label(muteLabel));
    this.mute.title = muteLabel;
    this.mute.setAttribute('aria-pressed', String(muted || this.audioBlocked));
    this.mute.disabled = !sound; this.volume.disabled = !sound;
    this.menuVolume.disabled = !sound;
    this.menuVolume.value = this.volume.value;
    const volumeLabel = `${this.volume.value}%`;
    this.volumeValue.textContent = sound ? volumeLabel : this.translate('No audio');
    this.volume.setAttribute('aria-valuetext', volumeLabel);
    this.menuVolume.setAttribute('aria-valuetext', volumeLabel);
    this.level.hidden = !sound;
    this.enableVideo.hidden = !this.videoBlocked;
    this.fullscreen.disabled = !this.video.srcObject || (!this.hostFullscreenAvailable && !document.fullscreenEnabled);
    const fullscreenLabel = this.translate(this.isFullscreen() ? 'Exit full screen' : 'Full screen');
    this.fullscreen.setAttribute('aria-pressed', String(this.isFullscreen()));
    this.fullscreen.setAttribute('aria-label', this.label(fullscreenLabel));
    this.fullscreen.title = fullscreenLabel;
    if (!sound) this.level.value = 0;
  }
  async play({ retryAudio = false } = {}) {
    const current = this.video.srcObject;
    if (!current) return;
    this.observeFirstFrame(current);
    const attempt = ++this.playAttempt;
    const stillCurrent = () => attempt === this.playAttempt && current === this.video.srcObject;
    if (retryAudio) this.audioBlocked = false;
    const wantsAudio = this.hasAudio() && !this.userMuted && this.video.volume > 0;
    // Audio and video tracks can arrive separately. Reapply the viewer's audio
    // preference when the stream gains a live audio track.
    this.video.muted = !wantsAudio || this.audioBlocked;
    try { await this.video.play(); if (stillCurrent()) this.videoBlocked = false; }
    catch (error) {
      if (!stillCurrent() || error.name === 'AbortError') return;
      if (error.name !== 'NotAllowedError') { this.report(error); return; }
      if (this.video.muted) this.videoBlocked = true;
      else {
        this.audioBlocked = true;
        this.video.muted = true;
        try { await this.video.play(); if (stillCurrent()) this.videoBlocked = false; }
        catch { if (stillCurrent()) this.videoBlocked = true; }
      }
    }
    if (stillCurrent()) this.sync();
  }
  async toggleFullscreen() {
    if (!this.video.srcObject) return;
    if (this.hostFullscreenAvailable) { this.requestHostFullscreen(!this.hostFullscreen); return; }
    try {
      if (document.fullscreenElement === this.section) await document.exitFullscreen();
      else await this.section.requestFullscreen();
    } catch (error) { this.report(error); }
  }
  clear() {
    ++this.playAttempt;
    this.observeFirstFrame(null);
    this.setSourceSuspended('');
    this.volumeMenu.hidden = true;
    if (this.hostFullscreen) { this.requestHostFullscreen(false); this.setHostFullscreen(false); }
    if (document.fullscreenElement === this.section) void document.exitFullscreen().catch(() => {});
    const previous = this.video.srcObject;
    this.video.srcObject = null;
    previous?.getTracks().forEach(track => track.stop());
    this.audioBlocked = false; this.videoBlocked = false;
    this.video.muted = this.userMuted;
    this.level.value = 0; this.sync();
  }
  dispose() {
    this.events.abort();
    this.clear();
    clearTimeout(this.controlsTimeout);
  }
  setHostFullscreen(enabled) {
    if (enabled === this.hostFullscreen) return;
    this.hostFullscreen = enabled;
    document.documentElement.classList.toggle('host-fullscreen', enabled);
    this.fullscreenChanged();
  }
}
