(function (root) {
  'use strict';

  const ids = ['scene', 'run', 'play', 'restart', 'audition', 'scrub', 'speed',
    'status', 'position', 'elapsed', 'duration', 'stage', 'evidence', 'error',
    'motion', 'speech-text', 'generate-form', 'connection', 'reconnect'];
  const nodes = Object.fromEntries(ids.map(id => [id, document.getElementById(id)]));
  for (const id of ids) if (!nodes[id]) throw new Error('Live sculpture is missing #' + id);
  const state = {live: true, phase: 'idle', elapsed: 0, progress: 0, stage: 'waiting',
    position: 0, duration: 0, playing: false, reducedMotion: false, signal: null, fixture: null};
  const motionPreference = root.matchMedia('(prefers-reduced-motion: reduce)');
  let connected = false, busy = false, disposed = false, frame = null, generation = 0, autoplay = 0;
  let startedAt = 0, audioUrl = '', activeRequest = null, scrubbing = false, resumeAfterScrub = false;
  const player = new root.PrototypePlayer.Player({host: root, onChange: invalidate});
  const view = root.createPrototypeView(nodes.scene, {seek, audition, invalidate});
  const time = seconds => Math.max(0, seconds).toFixed(3) + ' s';
  const validText = text => text.length > 0 && text.length <= 96 && /^[\x20-\x7e]+$/.test(text);

  function showError(message) { nodes.error.textContent = message; nodes.error.hidden = false; }
  function clearError() { nodes.error.textContent = ''; nodes.error.hidden = true; }

  function sync() {
    state.playing = player.playing;
    if (state.phase === 'ready') state.position = player.currentPosition();
    document.body.dataset.phase = state.phase;
    nodes['speech-text'].disabled = busy;
    nodes.run.disabled = busy || !connected || !validText(nodes['speech-text'].value.trim());
    nodes.run.textContent = busy ? 'Generating…' : 'Generate';
    nodes.reconnect.disabled = busy;
    nodes.speed.disabled = busy;
    const ready = state.phase === 'ready';
    for (const id of ['play', 'restart', 'audition', 'scrub']) nodes[id].disabled = !ready;
    nodes.play.textContent = state.playing ? 'Pause' : 'Play';
    nodes.position.textContent = time(state.position);
    nodes.duration.textContent = time(state.duration);
    nodes.elapsed.textContent = time(state.elapsed);
    if (!scrubbing) nodes.scrub.value = String(state.position);
    const count = document.getElementById('text-count');
    if (count) count.textContent = nodes['speech-text'].value.length + ' / 96';
    if (busy) {
      nodes.status.textContent = state.stage === 'preparing' ? 'Preparing your request'
        : state.stage === 'acoustic' ? 'ESP32 is shaping speech'
          : state.stage === 'vocoder' ? 'ESP32 is forming audio' : 'Waiting for completed audio';
      nodes.stage.textContent = state.stage === 'preparing' ? 'Waiting for the board to acknowledge this phrase'
        : state.stage === 'acoustic' ? 'Phrase accepted · waiting for acoustic output'
          : state.stage === 'vocoder' ? time(state.signal.receivedSamples / 16000) + ' / ' + time(state.duration) + ' audio formed'
            : 'This firmware returns audio after generation';
    } else if (ready && nodes.error.hidden) {
      const ended = state.position >= state.duration - 1 / state.signal.sampleRate;
      nodes.status.textContent = state.playing ? 'Playing your generated speech'
        : ended ? 'Playback finished · Restart plays it again' : 'Ready · Play or inspect a moment';
      nodes.stage.textContent = 'Sculpture built from this generation’s audio';
    }
  }

  function invalidate() {
    if (!disposed && frame == null && !document.hidden) frame = root.requestAnimationFrame(draw);
  }
  function draw(timestamp) {
    frame = null;
    if (disposed || document.hidden) return;
    if (busy) state.elapsed = Math.max(0, timestamp - startedAt) / 1000;
    sync();
    const settling = view.draw(state) === true;
    if (busy || player.playing || settling) invalidate();
  }

  async function readGeneration(response, text, onEvent) {
    const reader = response.body.getReader();
    const decoder = new root.TextDecoder('utf-8', {fatal: true});
    const pcm = new Uint8Array(294 * 160 * 2);
    let pending = '', length = 0, records = 0, received = 0, begin = null, stage = null, terminal = null;
    function consume(line) {
      if (line.length > 131072 || ++records > 2048 || terminal) throw new Error('The audio stream has invalid or excessive records.');
      const event = JSON.parse(line);
      if (event.type === 'error') throw new Error(event.error || 'The ESP32 generation failed.');
      if (event.type === 'begin') {
        const m = event.metadata;
        if (begin || !m || m.phrase !== text || !/^[0-9a-f]{16}$/.test(m.nonce) ||
            !m.firmware_commit || typeof m.firmware_commit !== 'string' || m.sample_rate !== 16000) {
          throw new Error('The audio stream did not acknowledge this generation.');
        }
        begin = m;
      } else {
        if (!begin || (event.type === 'complete' ? event.metadata && event.metadata.nonce : event.nonce) !== begin.nonce) {
          throw new Error('The audio stream belongs to a different generation.');
        }
        if (event.type === 'stage') {
          if (!begin.progressive_pcm || stage || received || event.stage !== 'acoustic_complete' ||
              !Number.isInteger(event.frames) || event.frames < 1 || event.frames > 294 ||
              event.samples !== event.frames * 160 || !Number.isSafeInteger(event.elapsed_us) || event.elapsed_us <= 0) {
            throw new Error('The audio stream has an invalid acoustic stage.');
          }
          stage = event;
        } else if (event.type === 'pcm') {
          if ((begin.progressive_pcm && !stage) || event.offset !== received || typeof event.pcm_base64 !== 'string' ||
              !event.pcm_base64.length || event.pcm_base64.length > 125500 ||
              !/^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?$/.test(event.pcm_base64)) {
            throw new Error('Audio blocks are missing, reordered, or invalid.');
          }
          const bytes = Uint8Array.from(root.atob(event.pcm_base64), character => character.charCodeAt(0));
          if (!bytes.length || bytes.length % 2 || received + bytes.length / 2 > (stage ? stage.samples : 294 * 160)) {
            throw new Error('The audio stream exceeded its declared length.');
          }
          pcm.set(bytes, received * 2); received += bytes.length / 2;
          event.pcm = bytes;
        } else if (event.type === 'complete') {
          if (begin.progressive_pcm && !stage) throw new Error('The audio stream ended before its acoustic stage.');
          terminal = event;
        } else throw new Error('The audio stream returned an unknown event.');
      }
      onEvent(event);
    }
    try {
      while (true) {
        const {value, done} = await reader.read();
        pending += decoder.decode(value, {stream: !done});
        length += value ? value.length : 0;
        if (length > 400000) throw new Error('The audio stream is too large.');
        let newline;
        while ((newline = pending.indexOf('\n')) >= 0) {
          const line = pending.slice(0, newline).trim(); pending = pending.slice(newline + 1);
          if (!line) throw new Error('The audio stream contained an empty record.');
          consume(line);
        }
        if (pending.length > 131072) throw new Error('The audio stream record is too large.');
        if (done) break;
      }
      if (pending || !terminal) throw new Error('The audio stream ended before a complete recording arrived.');
      return {...terminal, stream: {begin, stage, pcm: pcm.subarray(0, received * 2)}};
    } finally { await reader.cancel().catch(() => {}); }
  }

  async function request(path, options = {}, timeout = 5000, stream = null) {
    const controller = new root.AbortController();
    const timer = root.setTimeout(() => controller.abort(), timeout);
    if (options.method === 'POST') activeRequest = controller;
    try {
      const response = await root.fetch(path, {...options, cache: 'no-store', signal: controller.signal});
      if (response.ok && stream && (response.headers.get('Content-Type') || '').includes('application/x-ndjson')) {
        return await readGeneration(response, stream.text, stream.onEvent);
      }
      let data;
      try { data = await response.json(); }
      catch (_) { throw new Error('The live preview server returned an unreadable response. Reload this page.'); }
      if (!response.ok) throw new Error(data.error || 'The live request failed. Try again.');
      return data;
    } catch (error) {
      if (error.name === 'AbortError') throw new Error('The request timed out. The ESP32 may still be working; check the connection before retrying.');
      throw error;
    } finally {
      root.clearTimeout(timer);
      if (activeRequest === controller) activeRequest = null;
    }
  }

  async function checkConnection() {
    if (busy || disposed) return;
    nodes.reconnect.disabled = true;
    nodes.connection.textContent = 'Checking USB connection…';
    try {
      const result = await request('/api/live/status');
      if (disposed) return;
      connected = result.available === true && result.busy !== true;
      nodes.connection.textContent = result.busy ? 'ESP32 is busy. Check again when it finishes.'
        : connected ? 'USB connection available · Generation runs on the ESP32'
          : 'Connect the ESP32 to this Mac with a USB data cable, then check again.';
    } catch (error) {
      if (disposed) return;
      connected = false;
      nodes.connection.textContent = 'Cannot reach the live preview server. Keep it running on the Mac and check again.';
    } finally { if (!disposed) { sync(); invalidate(); } }
  }

  function verifyResult(result, text) {
    const metadata = result.metadata;
    if (!metadata || metadata.phrase !== text || !/^[0-9a-f]{16}$/.test(metadata.nonce) ||
        typeof metadata.firmware_commit !== 'string' || !metadata.firmware_commit ||
        metadata.sample_rate !== 16000 || !Number.isInteger(metadata.frames) ||
        metadata.frames < 1 || metadata.frames > 294 || metadata.samples !== metadata.frames * 160 ||
        !Number.isSafeInteger(metadata.elapsed_us) || metadata.elapsed_us <= 0 ||
        !/^[0-9a-f]{8}$/.test(metadata.pcm_crc32) ||
        typeof result.audio_base64 !== 'string' || result.audio_base64.length > 125500) {
      throw new Error('The returned recording did not match this generation. Generate again.');
    }
    const bytes = Uint8Array.from(root.atob(result.audio_base64), character => character.charCodeAt(0));
    const parsed = root.PrototypePlayer.parseAndVerifyWav(bytes.buffer, metadata);
    if (result.stream) {
      const {begin, stage, pcm} = result.stream;
      if (metadata.firmware_commit !== begin.firmware_commit ||
          (stage && (metadata.frames !== stage.frames || metadata.samples !== stage.samples)) ||
          pcm.length !== parsed.pcm.length || pcm.some((byte, index) => byte !== parsed.pcm[index])) {
        throw new Error('The completed recording does not match the incoming audio. Generate again.');
      }
    }
    return {metadata, bytes, parsed};
  }

  async function generate() {
    if (busy || disposed) return;
    const text = nodes['speech-text'].value.trim();
    if (!validText(text)) { showError('Enter 1–96 printable English characters. Emoji and curly quotes are not supported.'); return; }
    if (!connected) { showError('Check the USB connection before generating.'); return; }
    const currentGeneration = ++generation;
    const currentAutoplay = ++autoplay;
    clearError();
    // Unlock audio from the submit gesture; a playback failure must not discard a valid generation.
    const activation = player.activate().then(() => null, error => error);
    player.pause();
    busy = true;
    state.phase = 'working'; state.stage = 'preparing'; state.signal = null; state.progress = 0;
    state.fixture = {phrase: text}; state.position = 0; state.duration = 0; state.elapsed = 0;
    startedAt = root.performance.now();
    nodes.evidence.textContent = 'Connecting this phrase to a fresh generation on the ESP32.';
    sync(); invalidate();
    try {
      const result = await request('/api/live/generate', {
        method: 'POST', headers: {'Content-Type': 'application/json', 'X-Sculpture-Request': '1', Accept: 'application/x-ndjson'},
        body: JSON.stringify({text})
      }, 100000, {text, onEvent(event) {
        if (disposed || currentGeneration !== generation) return;
        if (event.type === 'begin') {
          state.fixture = event.metadata;
          state.stage = event.metadata.progressive_pcm ? 'acoustic' : 'waiting';
          nodes.evidence.textContent = event.metadata.progressive_pcm
            ? 'Phrase acknowledged by ESP32 · waiting for acoustic output'
            : 'This firmware buffers audio. The verified sculpture appears when generation finishes.';
        } else if (event.type === 'stage') {
          state.signal = new root.PrototypePlayer.ProgressiveSignal(event.samples);
          state.duration = state.signal.duration; state.stage = 'vocoder';
          nodes.evidence.textContent = 'Acoustic output complete · ' + event.frames + ' frames in ' + time(event.elapsed_us / 1000000) +
            ' · Terrain grows from incoming PCM. Playback waits for final verification.';
        } else if (event.type === 'pcm' && state.signal) {
          state.signal.append(event.offset, event.pcm);
          state.progress = state.signal.receivedSamples / state.signal.samples.length;
        }
        sync(); invalidate();
      }});
      if (disposed || currentGeneration !== generation) return;
      const {metadata, bytes, parsed} = verifyResult(result, text);
      const signal = state.signal || new root.PrototypePlayer.ProgressiveSignal(metadata.samples).append(0, parsed.pcm);
      const nextUrl = root.URL.createObjectURL(new root.Blob([bytes], {type: 'audio/wav'}));
      player.load(signal, nextUrl);
      if (audioUrl) root.URL.revokeObjectURL(audioUrl);
      audioUrl = nextUrl;
      state.signal = signal; state.fixture = metadata; state.duration = signal.duration;
      state.elapsed = metadata.elapsed_us / 1000000; state.phase = 'ready'; state.stage = 'ready'; state.progress = 1;
      nodes.scrub.min = '0'; nodes.scrub.max = String(signal.duration); nodes.scrub.step = String(1 / signal.sampleRate);
      nodes.evidence.textContent = '“' + metadata.phrase + '” · ESP32 generation ' + time(state.elapsed) +
        ' · Audio ' + time(signal.duration) + ' · CRC32 ' + metadata.pcm_crc32 + ' · ' + metadata.firmware_commit;
      busy = false;
      sync(); invalidate();
      const activationError = await activation;
      if (disposed || currentGeneration !== generation || currentAutoplay !== autoplay) return;
      if (activationError) showError('Your speech is ready. Tap Play to start audio.');
      else if (!document.hidden) await play();
    } catch (error) {
      if (disposed || currentGeneration !== generation) return;
      state.phase = 'error'; state.stage = 'error'; state.signal = null; state.progress = 0; state.duration = 0;
      nodes.status.textContent = 'Generation did not finish';
      nodes.stage.textContent = 'No audio from this request';
      nodes.evidence.textContent = '';
      showError(error.message || 'Generation failed. Check the USB connection and try again.');
    } finally { if (!disposed && currentGeneration === generation) { busy = false; sync(); invalidate(); } }
  }

  function audioFailure(error) {
    player.pause();
    showError('Audio is ready but playback could not start. Tap Play to retry. ' + error.message);
    invalidate();
  }
  function play() {
    if (state.phase !== 'ready') return Promise.resolve();
    autoplay++;
    clearError(); return player.play(player.currentPosition()).catch(audioFailure);
  }
  function pause() { autoplay++; player.pause(); invalidate(); }
  function restart() {
    if (state.phase !== 'ready') return Promise.resolve();
    autoplay++;
    clearError(); return player.restart(true).catch(audioFailure);
  }
  function seek(seconds, shouldPlay = false) {
    if (state.phase !== 'ready') return Promise.resolve();
    autoplay++;
    return player.seek(seconds, shouldPlay).catch(audioFailure);
  }
  function audition(seconds = player.currentPosition()) {
    if (state.phase !== 'ready') return Promise.resolve();
    autoplay++;
    clearError(); return player.audition(seconds).catch(audioFailure);
  }
  function setMotion() {
    state.reducedMotion = !nodes.motion.checked || motionPreference.matches;
    document.body.dataset.reducedMotion = String(state.reducedMotion); invalidate();
  }
  nodes['generate-form'].addEventListener('submit', event => { event.preventDefault(); void generate(); });
  nodes['speech-text'].addEventListener('input', () => {
    clearError();
    if (nodes['speech-text'].value && !/^[\x20-\x7e]+$/.test(nodes['speech-text'].value)) {
      showError('Use plain English text without emoji, line breaks or curly quotes.');
    }
    sync();
  });
  nodes.reconnect.addEventListener('click', () => { void checkConnection(); });
  nodes.play.addEventListener('click', () => player.playing ? pause() : void play());
  nodes.restart.addEventListener('click', () => { void restart(); });
  nodes.audition.addEventListener('click', () => { void audition(); });
  nodes.speed.addEventListener('change', () => { void player.setRate(nodes.speed.value).catch(audioFailure); });
  nodes.scrub.addEventListener('pointerdown', event => {
    if (state.phase !== 'ready') return;
    scrubbing = true; resumeAfterScrub = player.playing;
    nodes.scrub.setPointerCapture(event.pointerId); pause();
  });
  nodes.scrub.addEventListener('input', () => { void seek(nodes.scrub.value, !scrubbing && player.playing); });
  function releaseScrub(event) {
    if (!scrubbing) return;
    scrubbing = false;
    void seek(nodes.scrub.value, event.type !== 'pointercancel' && resumeAfterScrub);
    resumeAfterScrub = false;
  }
  nodes.scrub.addEventListener('pointerup', releaseScrub);
  nodes.scrub.addEventListener('pointercancel', releaseScrub);
  nodes.motion.addEventListener('change', setMotion);
  motionPreference.addEventListener('change', setMotion);
  root.addEventListener('resize', invalidate);
  document.addEventListener('visibilitychange', () => { if (!document.hidden) invalidate(); });
  root.addEventListener('pagehide', event => {
    pause();
    if (event.persisted) return;
    disposed = true;
    if (activeRequest) activeRequest.abort();
    if (frame != null) root.cancelAnimationFrame(frame);
    view.destroy(); player.destroy();
    if (audioUrl) root.URL.revokeObjectURL(audioUrl);
  });
  root.addEventListener('pageshow', event => { if (event.persisted) invalidate(); });
  root.prototypeApp = {generate, play, pause, restart, seek, get state() { return {...state}; }};
  nodes.status.textContent = 'Enter text, then Generate';
  nodes.stage.textContent = 'Your speech will become the sculpture';
  setMotion(); sync(); void checkConnection();
})(window);
