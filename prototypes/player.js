(function (root) {
  'use strict';

  function fourCC(view, offset) {
    return String.fromCharCode(view.getUint8(offset), view.getUint8(offset + 1),
      view.getUint8(offset + 2), view.getUint8(offset + 3));
  }

  function crc32(bytes) {
    let crc = 0xffffffff;
    for (const byte of bytes) {
      crc ^= byte;
      for (let bit = 0; bit < 8; bit++) {
        crc = (crc >>> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
      }
    }
    return ((crc ^ 0xffffffff) >>> 0).toString(16).padStart(8, '0');
  }

  function parseAndVerifyWav(buffer, fixture) {
    const view = new DataView(buffer);
    if (view.byteLength < 44 || fourCC(view, 0) !== 'RIFF' || fourCC(view, 8) !== 'WAVE') {
      throw new Error('The recording is not a RIFF/WAVE file.');
    }
    if (view.getUint32(4, true) + 8 > view.byteLength) {
      throw new Error('The recording has a truncated RIFF body.');
    }
    let format = null;
    let dataOffset = -1;
    let dataBytes = 0;
    for (let offset = 12; offset + 8 <= view.byteLength;) {
      const type = fourCC(view, offset);
      const size = view.getUint32(offset + 4, true);
      const body = offset + 8;
      if (body + size > view.byteLength) throw new Error('The recording has a truncated WAV chunk.');
      if (type === 'fmt ' && size >= 16) {
        format = {
          encoding: view.getUint16(body, true), channels: view.getUint16(body + 2, true),
          sampleRate: view.getUint32(body + 4, true), byteRate: view.getUint32(body + 8, true),
          blockAlign: view.getUint16(body + 12, true), bits: view.getUint16(body + 14, true)
        };
      } else if (type === 'data' && dataOffset < 0) {
        dataOffset = body;
        dataBytes = size;
      }
      offset = body + size + (size & 1);
    }
    if (!format || format.encoding !== 1 || format.channels !== 1 || format.bits !== 16 ||
        format.blockAlign !== 2 || format.byteRate !== format.sampleRate * 2 ||
        dataOffset < 0 || !dataBytes || (dataBytes & 1)) {
      throw new Error('The recording must be mono 16-bit PCM WAV.');
    }
    const count = dataBytes / 2;
    const expectedRate = Number(fixture.sample_rate);
    const expectedCount = Number(fixture.samples);
    if (format.sampleRate !== expectedRate) throw new Error('Recording sample rate does not match fixture metadata.');
    if (count !== expectedCount) throw new Error('Recording sample count does not match fixture metadata.');
    const pcm = new Uint8Array(buffer, dataOffset, dataBytes);
    if (crc32(pcm) !== String(fixture.pcm_crc32).toLowerCase()) {
      throw new Error('Recording checksum does not match fixture metadata.');
    }
    const samples = new Float32Array(count);
    for (let i = 0; i < count; i++) samples[i] = view.getInt16(dataOffset + i * 2, true) / 32768;
    return {samples, sampleRate: format.sampleRate, duration: count / format.sampleRate, pcm};
  }

  function analyzeSignal(parsed) {
    const {samples, sampleRate, duration} = parsed;
    const peaks = new Float32Array(256);
    for (let bin = 0; bin < peaks.length; bin++) {
      const from = Math.floor(bin * samples.length / peaks.length);
      const to = Math.max(from + 1, Math.floor((bin + 1) * samples.length / peaks.length));
      let sum = 0;
      for (let i = from; i < to; i++) sum += samples[i] * samples[i];
      peaks[bin] = Math.sqrt(sum / (to - from));
    }
    let peakMax = 1e-9;
    for (const value of peaks) peakMax = Math.max(peakMax, value);
    for (let i = 0; i < peaks.length; i++) peaks[i] /= peakMax;

    const frames = 96;
    const bins = 32;
    const windowSize = 128;
    const spectrum = new Float32Array(frames * bins);
    const table = Array.from({length: bins}, (_, bin) => {
      const cos = new Float32Array(windowSize);
      const sin = new Float32Array(windowSize);
      for (let n = 0; n < windowSize; n++) {
        const angle = 2 * Math.PI * (bin + 1) * n / windowSize;
        cos[n] = Math.cos(angle); sin[n] = Math.sin(angle);
      }
      return {cos, sin};
    });
    let spectrumMax = 1e-9;
    for (let frame = 0; frame < frames; frame++) {
      const center = Math.round(frame * (samples.length - 1) / (frames - 1));
      const start = center - windowSize / 2;
      for (let bin = 0; bin < bins; bin++) {
        let real = 0, imaginary = 0;
        for (let n = 0; n < windowSize; n++) {
          const index = start + n;
          const sample = index >= 0 && index < samples.length ? samples[index] : 0;
          const hann = 0.5 - 0.5 * Math.cos(2 * Math.PI * n / (windowSize - 1));
          real += sample * hann * table[bin].cos[n];
          imaginary -= sample * hann * table[bin].sin[n];
        }
        const value = Math.sqrt(real * real + imaginary * imaginary);
        spectrum[frame * bins + bin] = value;
        spectrumMax = Math.max(spectrumMax, value);
      }
    }
    for (let i = 0; i < spectrum.length; i++) spectrum[i] = Math.sqrt(spectrum[i] / spectrumMax);
    return {samples, sampleRate, duration, peaks, spectrum, spectrumFrames: frames, spectrumBins: bins};
  }

  // A fixed time grid and fixed amplitude scale keep completed terrain immutable.
  class ProgressiveSignal {
    constructor(sampleCount, sampleRate = 16000) {
      if (!Number.isInteger(sampleCount) || sampleCount < 160 || sampleCount > 294 * 160 || sampleRate !== 16000) {
        throw new Error('Invalid progressive audio dimensions.');
      }
      this.samples = new Float32Array(sampleCount);
      this.sampleRate = sampleRate;
      this.duration = sampleCount / sampleRate;
      this.spectrumFrames = 96; this.spectrumBins = 32;
      this.spectrum = new Float32Array(96 * 32);
      this.receivedSamples = 0; this.availableFrames = 0;
      this.table = Array.from({length: 32}, (_, bin) => Array.from({length: 128}, (_, n) => {
        const hann = .5 - .5 * Math.cos(2 * Math.PI * n / 127);
        const angle = 2 * Math.PI * (bin + 1) * n / 128;
        return [hann * Math.cos(angle), hann * Math.sin(angle)];
      }));
    }

    append(offset, pcm) {
      if (offset !== this.receivedSamples || !pcm.length || pcm.length % 2 || offset + pcm.length / 2 > this.samples.length) {
        throw new Error('Audio blocks are missing, reordered, or too long.');
      }
      const view = new DataView(pcm.buffer, pcm.byteOffset, pcm.byteLength);
      for (let i = 0; i < pcm.length / 2; i++) this.samples[offset + i] = view.getInt16(i * 2, true) / 32768;
      this.receivedSamples += pcm.length / 2;
      while (this.availableFrames < 96) {
        const frame = this.availableFrames;
        const start = Math.round(frame * (this.samples.length - 1) / 95) - 64;
        // Pad only the real beginning/end, never the moving receive boundary.
        if (Math.min(this.samples.length, start + 128) > this.receivedSamples) break;
        for (let bin = 0; bin < 32; bin++) {
          let real = 0, imaginary = 0;
          for (let n = 0; n < 128; n++) {
            const index = start + n;
            const sample = index >= 0 && index < this.samples.length ? this.samples[index] : 0;
            real += sample * this.table[bin][n][0];
            imaginary -= sample * this.table[bin][n][1];
          }
          // Hann coherent gain: a full-scale bin-centred sine is 0 dBFS.
          const db = 20 * Math.log10(Math.max(Math.hypot(real, imaginary) / 31.75, 1e-9));
          this.spectrum[frame * 32 + bin] = Math.max(0, Math.min(1, (db + 72) / 72));
        }
        this.availableFrames++;
      }
      return this;
    }
  }

  class Player {
    constructor(options = {}) {
      this.host = options.host || root;
      this.onChange = options.onChange || function () {};
      this.context = null;
      this.buffer = null;
      this.native = null;
      this.signal = null;
      this.audioUrl = '';
      this.source = null;
      this.offset = 0;
      this.startedAt = 0;
      this.startedOffset = 0;
      this.rate = 1;
      this.playing = false;
      this.segmentEnd = null;
      this.nativeTimer = null;
      this.operation = 0;
    }

    load(signal, audioUrl) {
      this.pause();
      this.signal = signal;
      this.audioUrl = audioUrl;
      this.offset = 0;
      this.buffer = null;
      if (this.native) {
        this.native.pause();
        this.native.src = audioUrl;
        this.native.load();
      }
      if (this.context) this._makeBuffer();
      this.onChange();
    }

    _makeBuffer() {
      if (!this.context || !this.signal || this.buffer) return;
      this.buffer = this.context.createBuffer(1, this.signal.samples.length, this.signal.sampleRate);
      this.buffer.getChannelData(0).set(this.signal.samples);
    }

    activate() {
      const Context = this.host.AudioContext || this.host.webkitAudioContext;
      if (Context) {
        if (!this.context) this.context = new Context();
        this._makeBuffer();
        return this.context.state === 'suspended' ? this.context.resume() : Promise.resolve();
      }
      if (!this.native) {
        const AudioElement = this.host.Audio;
        if (!AudioElement) return Promise.reject(new Error('This browser has no supported audio playback API.'));
        this.native = new AudioElement(this.audioUrl);
        this.native.preload = 'auto';
        this.native.addEventListener('ended', () => {
          this.offset = this.native.duration || (this.signal ? this.signal.duration : 0);
          this.playing = false; this.onChange();
        });
      }
      const attempt = this.native.play();
      this.native.pause();
      this.native.currentTime = this.offset;
      return attempt && typeof attempt.catch === 'function' ? attempt.catch(error => { throw error; }) : Promise.resolve();
    }

    _stopSource() {
      if (!this.source) return;
      const source = this.source;
      this.source = null;
      source.onended = null;
      try { source.stop(); } catch (_) {}
      source.disconnect();
    }

    currentPosition() {
      if (!this.signal) return 0;
      if (this.native) return Math.min(this.signal.duration, Number(this.native.currentTime) || 0);
      if (!this.playing || !this.context) return this.offset;
      const end = this.segmentEnd == null ? this.signal.duration : this.segmentEnd;
      return Math.min(end, this.startedOffset + (this.context.currentTime - this.startedAt) * this.rate);
    }

    async play(offset = this.offset, segmentSeconds = null) {
      if (!this.signal) throw new Error('The verified recording is not loaded yet.');
      const operation = ++this.operation;
      try {
        await this.activate();
      } catch (error) {
        if (operation !== this.operation) return;
        throw error;
      }
      if (operation !== this.operation) return;
      const duration = this.signal.duration;
      offset = Math.max(0, Math.min(duration, Number(offset) || 0));
      if (offset >= duration) offset = 0;
      this._pause();
      this.offset = offset;
      this.segmentEnd = segmentSeconds == null ? null : Math.min(duration, offset + segmentSeconds);
      if (this.native) {
        this.native.currentTime = offset;
        this.native.playbackRate = this.rate;
        this.playing = true;
        await this.native.play();
        if (operation !== this.operation) return;
        if (this.segmentEnd != null && typeof this.host.setTimeout === 'function') {
          this.nativeTimer = this.host.setTimeout(() => {
            if (!this.playing) return;
            this.native.pause();
            this.native.currentTime = this.segmentEnd;
            this.offset = this.segmentEnd;
            this.segmentEnd = null;
            this.nativeTimer = null;
            this.playing = false;
            this.onChange();
          }, (this.segmentEnd - offset) * 1000 / this.rate);
        }
        this.onChange();
        return;
      }
      this._makeBuffer();
      const source = this.context.createBufferSource();
      source.buffer = this.buffer;
      source.playbackRate.value = this.rate;
      source.connect(this.context.destination);
      this.source = source;
      this.startedAt = this.context.currentTime;
      this.startedOffset = offset;
      this.playing = true;
      source.onended = () => {
        if (this.source !== source) return;
        this.source = null;
        this.offset = this.segmentEnd == null ? duration : this.segmentEnd;
        this.segmentEnd = null;
        this.playing = false;
        source.disconnect();
        this.onChange();
      };
      const span = this.segmentEnd == null ? duration - offset : this.segmentEnd - offset;
      source.start(0, offset, span);
      this.onChange();
    }

    _pause() {
      if (this.playing) this.offset = this.currentPosition();
      this.playing = false;
      this.segmentEnd = null;
      if (this.nativeTimer != null && typeof this.host.clearTimeout === 'function') {
        this.host.clearTimeout(this.nativeTimer);
        this.nativeTimer = null;
      }
      this._stopSource();
      if (this.native && !this.native.paused) this.native.pause();
      this.onChange();
      return this.offset;
    }

    pause() {
      this.operation++;
      return this._pause();
    }

    seek(seconds, shouldPlay = false) {
      const duration = this.signal ? this.signal.duration : 0;
      const offset = Math.max(0, Math.min(duration, Number(seconds) || 0));
      this.pause();
      this.offset = offset;
      if (this.native) this.native.currentTime = offset;
      this.onChange();
      return shouldPlay ? this.play(offset) : Promise.resolve();
    }

    audition(seconds) { return this.play(seconds, 0.42); }
    restart(shouldPlay = true) { return this.seek(0, shouldPlay); }

    setRate(rate) {
      rate = Number(rate);
      if (rate !== 1 && rate !== 2) return Promise.resolve();
      const wasPlaying = this.playing;
      const position = this.currentPosition();
      const segmentEnd = this.segmentEnd;
      this.pause();
      this.rate = rate;
      if (this.native) this.native.playbackRate = rate;
      const sliceSeconds = segmentEnd == null ? null : Math.max(0, segmentEnd - position);
      const resumed = wasPlaying ? this.play(position, sliceSeconds) : Promise.resolve();
      this.onChange();
      return resumed;
    }

    destroy() {
      this.pause();
      if (this.context && typeof this.context.close === 'function') void this.context.close();
      if (this.native) this.native.removeAttribute('src');
    }
  }

  root.PrototypePlayer = {Player, parseAndVerifyWav, analyzeSignal, ProgressiveSignal, crc32};
})(typeof window !== 'undefined' ? window : globalThis);
