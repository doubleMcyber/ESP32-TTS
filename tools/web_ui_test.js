#!/usr/bin/env node
'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');

class Element {
  constructor(tag = 'div') {
    this.tag = tag;
    this.children = [];
    this.listeners = {};
    this.dataset = {};
    this.style = {};
    this.classList = {remove() {}};
    this.disabled = false;
    this.hidden = false;
    this.readOnly = false;
    this.textContent = '';
    this._value = '';
    this.selectedIndex = 0;
  }
  get options() { return this.children; }
  get value() {
    return this.tag === 'select' && this.children.length
      ? this.children[this.selectedIndex].value : this._value;
  }
  set value(value) {
    if (this.tag === 'select') {
      const index = this.children.findIndex(item => item.value === String(value));
      if (index >= 0) this.selectedIndex = index;
    } else this._value = String(value);
  }
  addEventListener(type, handler) { (this.listeners[type] ||= []).push(handler); }
  async emit(type, event = {}) {
    const payload = {target: this, currentTarget: this, ...event};
    await Promise.all((this.listeners[type] || []).map(fn => fn(payload)));
  }
  replaceChildren(...items) { this.children = items; this.selectedIndex = 0; }
  appendChild(item) { this.children.push(item); return item; }
  append(...items) { this.children.push(...items); }
  focus() { this.focused = true; }
  setAttribute(name, value) { this[name] = value; }
  removeAttribute(name) { delete this[name]; }
  setPointerCapture(pointerId) { this.capturedPointer = pointerId; }
  releasePointerCapture(pointerId) {
    if (this.capturedPointer === pointerId) this.capturedPointer = null;
  }
  getBoundingClientRect() { return {width: 320}; }
  getContext() {
    return {setTransform() {}, fillRect() {}, beginPath() {}, moveTo() {},
            lineTo() {}, stroke() {}};
  }
}

function response(body, {ok = true, statusText = '', run = null} = {}) {
  return {
    ok, statusText,
    headers: {get: name => name === 'X-SNT-Run' ? run : null},
    json: async () => body,
    blob: async () => body,
  };
}

function makeWav(sampleRate = 16000) {
  const bytes = Buffer.alloc(48);
  bytes.write('RIFF'); bytes.writeUInt32LE(40, 4); bytes.write('WAVE', 8);
  bytes.write('fmt ', 12); bytes.writeUInt32LE(16, 16);
  bytes.writeUInt16LE(1, 20); bytes.writeUInt16LE(1, 22);
  bytes.writeUInt32LE(sampleRate, 24); bytes.writeUInt32LE(sampleRate * 2, 28);
  bytes.writeUInt16LE(2, 32); bytes.writeUInt16LE(16, 34);
  bytes.write('data', 36); bytes.writeUInt32LE(4, 40);
  bytes.writeInt16LE(1, 44); bytes.writeInt16LE(-2, 46);
  return new Blob([bytes]);
}

const artifact = name => ({name, bytes: 1, sha256: name.repeat(64).slice(0, 64)});
const models = {
  hq: {id: 'hq', name: 'Width-64 / FARGAN', kernel_path: 'hq', simd: false,
       dual_core: false, artifacts: [artifact('a')]},
  legacy: {id: 'legacy', name: 'Legacy sanoTTS', kernel_path: 'legacy', simd: true,
           dual_core: true, artifacts: [artifact('b')]},
};
const phrases = Array.from({length: 8}, (_, id) => ({id, text: `Legacy ${id}`}));
const catalog = {firmware_commit: 'test', models, phrases,
                 text_input: {max_bytes: 96, max_ids: 80, max_frames: 294,
                              frame_samples: 160, sample_rate: 16000},
                 hq_phrases: [{text: 'Hello.', expected_frames: 142}]};
const metricsBase = {
  run_id: 99, phrase: 'Hello.', model: models.hq, samples: 2, sample_rate: 16000,
  pcm_crc32: '3ec59bc7', internal_free_before: 10, internal_free_after: 9,
  psram_free_before: 20, psram_free_after: 19, audio_ms: 0.125,
  elapsed_us: 1, rtf: 0.1, arena_peak: 1, arena_bytes: 2,
  workspace_bytes: 3, internal_cache_bytes: 4,
};

async function main() {
  const html = fs.readFileSync('main/index.html', 'utf8');
  const scripts = [...html.matchAll(/<script>([\s\S]*?)<\/script>/g)];
  assert.equal(scripts.length, 1, 'expected one inline application script');

  const nodes = new Map();
  const get = id => {
    if (!nodes.has(id)) nodes.set(id, new Element(['mode', 'phrase'].includes(id) ? 'select' : 'div'));
    return nodes.get(id);
  };
  const mode = get('mode');
  for (const value of ['hq', 'legacy']) {
    const option = new Element('option'); option.value = value; mode.appendChild(option);
  }
  const audio = get('audio');
  Object.assign(audio, {paused: true, ended: false, duration: 0, play: async () => {}});
  let audioTime = 0;
  let audioSeekWrites = 0;
  Object.defineProperty(audio, 'currentTime', {
    get: () => audioTime,
    set: value => { audioTime = Number(value); audioSeekWrites++; },
  });
  const document = {getElementById: get, createElement: tag => new Element(tag),
                    documentElement: new Element('html')};
  const calls = [];
  const controllers = [];
  class TestAbortController {
    constructor() {
      const listeners = [];
      this.signal = {
        aborted: false,
        addEventListener(type, handler) { if (type === 'abort') listeners.push(handler); },
      };
      this.abort = () => {
        if (this.signal.aborted) return;
        this.signal.aborted = true;
        for (const listener of listeners) listener();
      };
      controllers.push(this);
    }
  }
  let timerSequence = 0;
  const timers = new Map();
  const setTimeout = (callback, delay) => {
    const id = ++timerSequence;
    timers.set(id, {callback, delay});
    return id;
  };
  const clearTimeout = id => timers.delete(id);
  let scheduleFrame = callback => callback();
  let fetchBehavior = async url => {
    if (url === '/api/catalog') return response(catalog);
    throw new Error(`unexpected fetch ${url}`);
  };
  const context = {
    document, Blob, console, AbortController: TestAbortController,
    fetch: (url, options = {}) => { calls.push({url, options}); return fetchBehavior(url, options); },
    URL: {createObjectURL: () => 'blob:test', revokeObjectURL() {}},
    window: {devicePixelRatio: 1, addEventListener() {}},
    getComputedStyle: () => ({getPropertyValue: () => '#000'}),
    requestAnimationFrame: callback => { scheduleFrame(callback); return 1; },
    cancelAnimationFrame() {},
    setTimeout, clearTimeout,
  };
  vm.runInNewContext(scripts[0][1], context, {filename: 'main/index.html'});
  await new Promise(resolve => setImmediate(resolve));

  const preset = get('phrase');
  const input = get('speech-text');
  const button = get('synthesize');
  const error = get('error');
  assert.equal(mode.value, 'hq');
  assert.equal(preset.options.length, 1);
  assert.equal(input.value, 'Hello.');
  assert.equal(input.readOnly, false);
  assert.equal(get('model-name').textContent, models.hq.name);
  assert.equal(input.maxLength, 96);
  assert.equal(get('text-count').textContent, '6 / 96');
  assert.match(get('mode-guidance').textContent, /2\.94 seconds \(294 acoustic frames\)/);
  assert.match(get('text-hint').textContent, /96 bytes.*80 IDs/);

  fetchBehavior = async url => {
    assert.match(url, /^\/api\/speak\?id=/);
    return response({error: 'simulated device error'}, {ok: false, statusText: 'Failed'});
  };
  mode.value = 'legacy'; await mode.emit('change');
  assert.equal(preset.options.length, 8);
  assert.equal(input.readOnly, true);
  assert.equal(get('model-name').textContent, models.legacy.name);
  for (let id = 0; id < 8; id++) {
    preset.selectedIndex = id; await preset.emit('change');
    const before = calls.length;
    await button.emit('click');
    assert.equal(calls.length, before + 1);
    assert.equal(calls[before].url, `/api/speak?id=${id}`);
    assert.equal(calls[before].options.method, undefined);
    assert.ok(calls[before].options.signal);
    assert.equal(input.value, `Legacy ${id}`, 'failed request changed preset text');
    assert.equal(button.disabled, false, 'failed request did not recover controls');
    assert.equal(error.textContent, 'simulated device error');
  }
  const legacyMetrics = {...metricsBase, run_id: 98, phrase: 'Legacy 0',
                         model: models.legacy, sample_rate: 22050};
  fetchBehavior = async url => url.startsWith('/api/speak?')
    ? response(makeWav(22050), {run: '98'}) : response(legacyMetrics);
  preset.selectedIndex = 0; await button.emit('click');
  assert.equal(get('arena-label').textContent, 'Legacy arena measured high-water');

  mode.value = 'hq'; await mode.emit('change');
  assert.equal(input.value, 'Hello.');
  let release;
  const held = new Promise(resolve => { release = resolve; });
  fetchBehavior = async url => url === '/api/speak-text'
    ? held : response(metricsBase);
  const before = calls.length;
  const firstClick = button.emit('click');
  input.value = 'Changed while busy'; await input.emit('input');
  assert.equal(button.disabled, false);
  assert.equal(button.textContent, 'Cancel browser wait');
  assert.equal(mode.disabled, true);
  assert.equal(input.disabled, true);
  assert.equal(get('state-status-0').textContent, 'completed');
  assert.equal(get('state-status-1').textContent, 'current');
  assert.equal(get('state-1')['aria-current'], 'step');
  assert.equal(get('state-status-2').textContent, 'pending');
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(calls.filter(call => call.url === '/api/speak-text').length, 1);
  release(response(makeWav(), {run: '99'}));
  await firstClick;
  assert.equal(calls[before].options.method, 'POST');
  assert.equal(calls[before].options.headers['Content-Type'],
               'text/plain; charset=us-ascii');
  assert.equal(calls[before].options.body, 'Hello.');
  assert.equal(calls[before + 1].url, '/api/metrics?run=99');
  assert.equal(button.disabled, false);
  assert.equal(button.textContent, 'Synthesize and play');
  assert.equal(input.disabled, false);
  assert.equal(error.hidden, true);
  assert.equal(audio.src, 'blob:test');
  assert.equal(get('waveform-status').textContent, '2 samples');
  assert.equal(get('run-label').textContent, 'Run 99: Hello.');
  assert.equal(get('arena-label').textContent, 'HQ arena reservation');
  assert.equal(get('state-status-2').textContent, 'current');
  assert.equal(get('state-2')['aria-current'], 'step');
  assert.equal(get('state-1')['aria-current'], undefined);

  async function rejects(changes, message) {
    const scenario = {...metricsBase, ...changes};
    input.value = 'Hello.'; await input.emit('input');
    fetchBehavior = async url => url === '/api/speak-text'
      ? response(makeWav(), {run: '99'}) : response(scenario);
    await button.emit('click');
    assert.match(error.textContent, message);
    assert.equal(input.value, 'Hello.');
    assert.equal(button.disabled, false);
  }
  await rejects({samples: 3}, /sample counts differ/);
  await rejects({sample_rate: 22050}, /sample rates differ/);
  await rejects({pcm_crc32: '00000000'}, /checksums differ/);
  await rejects({model: models.legacy}, /different run or voice/);
  await rejects({run_id: 100}, /different run or voice/);

  const queuedFrames = [], callsBeforeAnimationTimeout = calls.length;
  scheduleFrame = callback => queuedFrames.push(callback);
  fetchBehavior = async url => { throw new Error(`unexpected fetch ${url}`); };
  const animationRequest = button.emit('click'), animationTimeout = [...timers.values()][0];
  assert.equal(animationTimeout.delay, 60000); animationTimeout.callback();
  assert.equal(calls.length, callsBeforeAnimationTimeout,
               'request started before the initial animation completed');
  assert.equal(button.textContent, 'Synthesize and play');
  assert.deepEqual([0, 1, 2].map(i => get(`state-status-${i}`).textContent), ['pending', 'pending', 'pending']);
  assert.equal([0, 1, 2].some(i => get(`state-${i}`)['aria-current']), false);
  scheduleFrame = callback => callback(); queuedFrames.shift()(); await animationRequest;

  let bodyStarted;
  const bodyIsReading = new Promise(resolve => { bodyStarted = resolve; });
  const callsBeforeBodyAbort = calls.length;
  fetchBehavior = async (url, options) => {
    if (url !== '/api/speak-text') throw new Error(`unexpected fetch ${url}`);
    const base = response(makeWav(), {run: '99'});
    return {...base, blob: async () => {
      bodyStarted();
      return new Promise((_, reject) => options.signal.addEventListener('abort', () => {
        const reason = new Error('aborted while decoding body');
        reason.name = 'AbortError';
        reject(reason);
      }));
    }};
  };
  input.value = 'Hello.'; await input.emit('input');
  const bodyRequest = button.emit('click');
  await bodyIsReading;
  const bodyCall = calls[callsBeforeBodyAbort];
  assert.equal(bodyCall.url, '/api/speak-text');
  assert.equal(bodyCall.options.signal.aborted, false);
  await button.emit('click');
  await bodyRequest;
  assert.equal(bodyCall.options.signal.aborted, true, 'cancel did not abort body decoding');
  assert.equal(button.disabled, false, 'cancel did not restore controls');
  assert.equal(button.textContent, 'Synthesize and play');
  assert.equal(error.hidden, true, 'local cancel was presented as a device error');
  assert.match(get('playback-note').textContent, /ESP32 may still be finishing synthesis/);
  assert.equal(calls.slice(callsBeforeBodyAbort).filter(call => call.url.startsWith('/api/metrics')).length, 0);

  let releaseTimedOut;
  const timedOutFetch = new Promise(resolve => { releaseTimedOut = resolve; });
  fetchBehavior = async url => url === '/api/speak-text'
    ? timedOutFetch : response(metricsBase);
  const timeoutRequest = button.emit('click');
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(timers.size, 1);
  const timeout = [...timers.values()][0];
  assert.equal(timeout.delay, 60000);
  timeout.callback();
  assert.equal(button.disabled, false, 'timeout did not restore controls synchronously');
  assert.match(error.textContent, /timed out after 60 seconds/);
  assert.equal(controllers.at(-1).signal.aborted, true);
  releaseTimedOut(response(makeWav(), {run: '99'}));
  await timeoutRequest;
  assert.match(error.textContent, /timed out after 60 seconds/,
               'late timed-out response overwrote timeout state');

  let releaseOld;
  let releaseNew;
  const oldResponse = new Promise(resolve => { releaseOld = resolve; });
  const newResponse = new Promise(resolve => { releaseNew = resolve; });
  let synthesisCall = 0;
  const staleStart = calls.length;
  fetchBehavior = async url => {
    if (url === '/api/speak-text') return ++synthesisCall === 1 ? oldResponse : newResponse;
    if (url === '/api/metrics?run=100') {
      return response({...metricsBase, run_id: 100, phrase: 'New request'});
    }
    throw new Error(`unexpected fetch ${url}`);
  };
  input.value = 'Old request'; await input.emit('input');
  const oldRequest = button.emit('click');
  await new Promise(resolve => setImmediate(resolve));
  await button.emit('click');
  input.value = 'New request'; await input.emit('input');
  const newRequest = button.emit('click');
  await new Promise(resolve => setImmediate(resolve));
  releaseOld(response(makeWav(), {run: '99'}));
  await oldRequest;
  assert.equal(button.textContent, 'Cancel browser wait',
               'stale response released the newer request');
  assert.equal(mode.disabled, true, 'stale response unlocked newer request controls');
  assert.equal(calls.slice(staleStart).some(call => call.url === '/api/metrics?run=99'), false,
               'stale response continued into telemetry');
  releaseNew(response(makeWav(), {run: '100'}));
  await newRequest;
  assert.equal(get('run-label').textContent, 'Run 100: New request');
  assert.equal(button.textContent, 'Synthesize and play');
  assert.equal(timers.size, 0, 'completed request left a timeout behind');

  const scrub = get('waveform-scrub');
  const seekWritesBeforeDrag = audioSeekWrites;
  await scrub.emit('pointerdown', {pointerId: 7});
  assert.equal(scrub.capturedPointer, 7);
  scrub.value = '1'; await scrub.emit('input');
  assert.equal(audioSeekWrites, seekWritesBeforeDrag,
               'pointer input sought before release');
  audioTime = 0;
  for (const event of ['timeupdate', 'seeked', 'play', 'pause', 'ended']) {
    await audio.emit(event);
    assert.equal(scrub.value, '1', `${event} overwrote active pointer drag`);
  }
  assert.equal(audioSeekWrites, seekWritesBeforeDrag,
               'playback events sought during active pointer drag');
  await scrub.emit('pointerup', {pointerId: 7});
  assert.equal(audioSeekWrites, seekWritesBeforeDrag + 1,
               'pointer release did not seek exactly once');
  assert.equal(audio.currentTime, 1 / 16000);
  assert.equal(scrub.capturedPointer, null);
  scrub.value = '0'; await scrub.emit('input');
  assert.equal(audioSeekWrites, seekWritesBeforeDrag + 2,
               'keyboard-style range input did not seek directly');

  const stalledNodes = new Map();
  const stalledGet = id => stalledNodes.has(id) ? stalledNodes.get(id) : stalledNodes.set(id, new Element()).get(id);
  let stalledTimer, stalledCatalogCall, releaseCatalog;
  const stalledCatalog = new Promise(resolve => { releaseCatalog = resolve; });
  vm.runInNewContext(scripts[0][1], {...context,
    document: {getElementById: stalledGet, createElement: tag => new Element(tag), documentElement: new Element('html')},
    fetch: (url, options) => { stalledCatalogCall = {url, options}; return stalledCatalog; },
    setTimeout: (callback, delay) => { stalledTimer = {callback, delay}; return 1; },
    clearTimeout() {}}, {filename: 'main/index.html:stalled-catalog'});
  assert.equal(stalledTimer.delay, 10000); stalledTimer.callback();
  assert.equal(stalledCatalogCall.options.signal.aborted, true);
  assert.match(stalledGet('error').textContent, /Reload the page to try again/);
  releaseCatalog(response(catalog)); await new Promise(resolve => setImmediate(resolve));
  assert.equal(stalledGet('firmware').textContent, '', 'late catalog response initialized the timed-out UI');

  console.log('web_ui_test: catalog/pre-animation timeouts, request ownership, stale responses, WAV contracts, and scrub dragging PASS');
}

main().catch(error => { console.error(error); process.exitCode = 1; });
