(function (root) {
  'use strict';

  const byId = id => document.getElementById(id);
  const required = ['scene', 'run', 'play', 'restart', 'audition', 'scrub', 'speed',
    'status', 'position', 'elapsed', 'duration', 'stage', 'evidence', 'error', 'motion'];
  const nodes = {};
  for (const id of required) {
    nodes[id] = byId(id);
    if (!nodes[id]) throw new Error('Prototype page is missing #' + id);
  }
  if (!root.PrototypePlayer) throw new Error('PrototypePlayer must load before app.js');
  if (typeof root.createPrototypeView !== 'function') {
    throw new Error('createPrototypeView(canvas, controls) must be defined before app.js');
  }

  const state = {
    phase: 'idle', elapsed: 0, progress: 0, stage: 'text', stageProgress: 0,
    position: 0, duration: 0, playing: false, reducedMotion: false,
    signal: null, fixture: null
  };
  const media = typeof root.matchMedia === 'function'
    ? root.matchMedia('(prefers-reduced-motion: reduce)') : null;
  const now = () => root.performance && root.performance.now ? root.performance.now() : Date.now();
  let frame = null;
  let dirty = true;
  let requested = false;
  let loadPromise = null;
  let workingLast = 0;
  let scrubbing = false;
  let resumeAfterScrub = false;

  function formatTime(seconds) {
    seconds = Math.max(0, Number(seconds) || 0);
    const minutes = Math.floor(seconds / 60);
    return minutes + ':' + (seconds - minutes * 60).toFixed(3).padStart(6, '0');
  }

  function showError(message) {
    nodes.error.textContent = message;
    nodes.error.hidden = false;
  }

  function clearError() {
    nodes.error.textContent = '';
    nodes.error.hidden = true;
  }

  function validateFixture(value) {
    const integer = key => Number.isInteger(value[key]) && value[key] > 0;
    if (!value || value.phrase !== 'Hello.' || typeof value.firmware_commit !== 'string' ||
        !integer('sample_rate') || !integer('samples') || !integer('elapsed_us') ||
        !integer('acoustic_us') || !integer('vocoder_us') || !integer('frames') ||
        !/^[0-9a-f]{8}$/i.test(value.pcm_crc32) || !Array.isArray(value.ids) ||
        value.ids.join(',') !== '0,50,83,54,156,31,4,0' || typeof value.audio_url !== 'string') {
      throw new Error('Fixture metadata is incomplete or unexpected.');
    }
    if (value.acoustic_us + value.vocoder_us > value.elapsed_us) {
      throw new Error('Fixture stage timings exceed its measured total.');
    }
    return value;
  }

  function setReducedMotion() {
    state.reducedMotion = !nodes.motion.checked || !!(media && media.matches);
    document.body.dataset.reducedMotion = state.reducedMotion ? 'true' : 'false';
    invalidate();
  }

  function stageAt(elapsed) {
    const total = state.fixture.elapsed_us / 1000000;
    const readableText = Math.min(1.2, total * 0.2);
    const measuredWork = state.fixture.acoustic_us + state.fixture.vocoder_us;
    const acousticShare = measuredWork ? state.fixture.acoustic_us / measuredWork : 0.5;
    const acousticEnd = readableText + (total - readableText) * acousticShare;
    if (elapsed < readableText) return ['text', elapsed / readableText];
    if (elapsed < acousticEnd) return ['acoustic', (elapsed - readableText) / (acousticEnd - readableText)];
    if (elapsed < total) return ['vocoder', (elapsed - acousticEnd) / (total - acousticEnd)];
    return ['ready', 1];
  }

  function updateWorking(timestamp) {
    if (state.phase !== 'working') return;
    const total = state.fixture.elapsed_us / 1000000;
    state.elapsed = Math.min(total, state.elapsed + Math.max(0, timestamp - workingLast) * player.rate / 1000);
    workingLast = timestamp;
    state.progress = state.elapsed / total;
    [state.stage, state.stageProgress] = stageAt(state.elapsed);
    if (state.elapsed >= total) {
      state.phase = 'ready';
      state.stage = 'ready';
      state.stageProgress = 1;
      nodes.status.textContent = 'Replay complete · playing the verified device recording';
      void player.restart(true).catch(audioFailure);
    }
  }

  function syncDom() {
    state.playing = player.playing;
    if (state.phase === 'ready') state.position = player.currentPosition();
    document.body.dataset.phase = state.phase;
    nodes.position.textContent = formatTime(state.position);
    nodes.elapsed.textContent = formatTime(state.elapsed);
    nodes.duration.textContent = formatTime(state.duration);
    nodes.stage.textContent = {
      text: 'Text setup · illustrated', acoustic: 'Acoustic model · illustrated',
      vocoder: 'Vocoder · illustrated', ready: 'Recorded output'
    }[state.stage];
    if (!scrubbing) nodes.scrub.value = String(state.position);
    nodes.play.textContent = state.playing ? 'Pause' : 'Play recording';
    const ready = state.phase === 'ready';
    nodes.play.disabled = !ready;
    nodes.restart.disabled = !ready;
    nodes.audition.disabled = !ready;
    nodes.scrub.disabled = !ready;
    if (ready && nodes.error.hidden) {
      const ended = state.duration > 0 && state.position >= state.duration - 1 / state.signal.sampleRate;
      nodes.status.textContent = state.playing
        ? 'Playing the verified ESP32 recording'
        : ended
          ? 'Verified ESP32 recording finished · Restart replays full Hello'
          : 'Verified ESP32 recording paused · Play resumes at ' + formatTime(state.position);
    }
    const description = byId('phase-description');
    if (description) description.textContent = state.phase === 'working'
      ? 'Stages are a visual reconstruction ending at the measured total; substage progress is illustrative.'
      : 'Playback is the checksum-verified WAV captured from the ESP32.';
  }

  function schedule() {
    if (frame == null && !document.hidden) frame = root.requestAnimationFrame(drawFrame);
  }

  function invalidate() {
    dirty = true;
    schedule();
  }

  function drawFrame(timestamp) {
    frame = null;
    if (document.hidden) return;
    updateWorking(timestamp);
    if (state.phase === 'ready') state.position = player.currentPosition();
    syncDom();
    requested = view.draw(state) === true;
    dirty = false;
    if (state.phase === 'working' || player.playing || requested || dirty) schedule();
  }

  function audioFailure(error) {
    player.pause();
    state.position = player.currentPosition();
    showError('Audio could not start. Tap Play recording to retry. ' + error.message);
    nodes.status.textContent = 'Verified recording ready · playback needs another tap';
    invalidate();
  }

  const player = new root.PrototypePlayer.Player({host: root, onChange: invalidate});
  const controls = {
    seek(seconds, play) { return seek(seconds, play === true); },
    audition(seconds) { return audition(seconds); },
    invalidate
  };
  const view = root.createPrototypeView(nodes.scene, controls);

  async function loadFixture() {
    if (state.signal && state.fixture) return;
    if (loadPromise) return loadPromise;
    nodes.run.disabled = true;
    nodes.status.textContent = 'Loading and verifying the recorded ESP32 output…';
    clearError();
    loadPromise = (async () => {
      const metadataResponse = await root.fetch('/fixture.json', {cache: 'no-store'});
      if (!metadataResponse.ok) throw new Error('Fixture metadata request failed.');
      const fixture = validateFixture(await metadataResponse.json());
      const audioResponse = await root.fetch(fixture.audio_url, {cache: 'no-store'});
      if (!audioResponse.ok) throw new Error('Recorded WAV request failed.');
      const parsed = root.PrototypePlayer.parseAndVerifyWav(await audioResponse.arrayBuffer(), fixture);
      const signal = root.PrototypePlayer.analyzeSignal(parsed);
      state.fixture = fixture;
      state.signal = signal;
      state.duration = signal.duration;
      nodes.scrub.min = '0';
      nodes.scrub.max = String(signal.duration);
      nodes.scrub.step = String(1 / signal.sampleRate);
      player.load(signal, fixture.audio_url);
      nodes.evidence.textContent = 'Recorded on ESP32 firmware ' + fixture.firmware_commit +
        ' · ' + fixture.samples.toLocaleString() + ' PCM samples · CRC32 ' + fixture.pcm_crc32.toLowerCase() +
        '. Pipeline motion is illustrative and ends at the measured ' +
        (fixture.elapsed_us / 1000000).toFixed(3) + ' s total.';
      nodes.status.textContent = 'Verified device recording ready · press Replay synthesis';
      nodes.run.disabled = false;
      syncDom();
      invalidate();
    })().catch(error => {
      loadPromise = null;
      state.phase = 'error';
      nodes.run.disabled = false;
      nodes.status.textContent = 'Recording unavailable · Replay synthesis retries the load';
      showError(error.message);
      invalidate();
      throw error;
    });
    return loadPromise;
  }

  async function run(activation) {
    clearError();
    try {
      await loadFixture();
      await (activation || player.activate());
      player.pause();
      state.phase = 'working';
      state.elapsed = 0;
      state.progress = 0;
      state.position = 0;
      state.stage = 'text';
      state.stageProgress = 0;
      workingLast = now();
      nodes.status.textContent = 'Illustrated pipeline replay · no inference is running';
      invalidate();
    } catch (error) {
      if (state.phase !== 'error') audioFailure(error);
    }
  }

  function seek(seconds, shouldPlay) {
    if (state.phase !== 'ready') return Promise.resolve();
    state.position = Math.max(0, Math.min(state.duration, Number(seconds) || 0));
    invalidate();
    return player.seek(state.position, shouldPlay).catch(audioFailure);
  }

  function play() {
    if (state.phase !== 'ready') return Promise.resolve();
    clearError();
    return player.play(state.position).catch(audioFailure);
  }

  function pause() {
    player.pause();
    state.position = player.currentPosition();
    invalidate();
  }

  function restart() {
    if (state.phase !== 'ready') return Promise.resolve();
    clearError();
    state.position = 0;
    return player.restart(true).catch(audioFailure);
  }

  function audition(seconds = state.position) {
    if (state.phase !== 'ready') return Promise.resolve();
    clearError();
    return player.audition(seconds).catch(audioFailure);
  }

  nodes.run.addEventListener('click', () => {
    const activation = player.activate();
    void run(activation);
  });
  nodes.play.addEventListener('click', () => player.playing ? pause() : void play());
  nodes.restart.addEventListener('click', () => { void restart(); });
  nodes.audition.addEventListener('click', () => { void audition(); });
  nodes.speed.addEventListener('change', () => {
    if (state.phase === 'working') updateWorking(now());
    void player.setRate(nodes.speed.value).catch(audioFailure);
    workingLast = now();
    invalidate();
  });
  nodes.scrub.addEventListener('pointerdown', () => {
    if (state.phase !== 'ready') return;
    scrubbing = true;
    resumeAfterScrub = player.playing;
    pause();
  });
  nodes.scrub.addEventListener('input', () => {
    const shouldPlay = !scrubbing && player.playing;
    void seek(nodes.scrub.value, shouldPlay);
  });
  nodes.scrub.addEventListener('change', () => {
    if (!scrubbing && Math.abs(Number(nodes.scrub.value) - state.position) > 1 / 16000) {
      void seek(nodes.scrub.value, player.playing);
    }
  });
  function releaseScrub() {
    if (!scrubbing) return;
    scrubbing = false;
    const resume = resumeAfterScrub;
    resumeAfterScrub = false;
    void seek(nodes.scrub.value, resume);
  }
  nodes.scrub.addEventListener('pointerup', releaseScrub);
  nodes.scrub.addEventListener('pointercancel', releaseScrub);
  nodes.motion.addEventListener('change', setReducedMotion);
  if (media && typeof media.addEventListener === 'function') media.addEventListener('change', setReducedMotion);
  document.addEventListener('visibilitychange', () => { if (!document.hidden) invalidate(); });
  root.addEventListener('resize', invalidate);
  root.addEventListener('pagehide', event => {
    if (event.persisted) {
      pause();
      return;
    }
    if (frame != null) root.cancelAnimationFrame(frame);
    frame = null;
    if (view.destroy) view.destroy();
    player.destroy();
  });
  root.addEventListener('pageshow', event => { if (event.persisted) invalidate(); });

  root.prototypeApp = {run, seek, play, pause, restart,
    get state() { return Object.assign({}, state); }};
  setReducedMotion();
  syncDom();
  schedule();
  void loadFixture().catch(function () {});
})(window);
