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
  async emit(type) { await Promise.all((this.listeners[type] || []).map(fn => fn({}))); }
  replaceChildren(...items) { this.children = items; this.selectedIndex = 0; }
  appendChild(item) { this.children.push(item); return item; }
  append(...items) { this.children.push(...items); }
  focus() { this.focused = true; }
  setAttribute(name, value) { this[name] = value; }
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

function makeWav() {
  const bytes = Buffer.alloc(48);
  bytes.write('RIFF'); bytes.writeUInt32LE(40, 4); bytes.write('WAVE', 8);
  bytes.write('fmt ', 12); bytes.writeUInt32LE(16, 16);
  bytes.writeUInt16LE(1, 20); bytes.writeUInt16LE(1, 22);
  bytes.writeUInt32LE(16000, 24); bytes.writeUInt32LE(32000, 28);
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
  Object.assign(audio, {paused: true, ended: false, duration: 0, currentTime: 0,
                        play: async () => {}});
  const document = {getElementById: get, createElement: tag => new Element(tag),
                    documentElement: new Element('html')};
  const calls = [];
  let fetchBehavior = async url => {
    if (url === '/api/catalog') return response(catalog);
    throw new Error(`unexpected fetch ${url}`);
  };
  const context = {
    document, Blob, console,
    fetch: (url, options = {}) => { calls.push({url, options}); return fetchBehavior(url, options); },
    URL: {createObjectURL: () => 'blob:test', revokeObjectURL() {}},
    window: {devicePixelRatio: 1, addEventListener() {}},
    getComputedStyle: () => ({getPropertyValue: () => '#000'}),
    requestAnimationFrame: callback => { callback(); return 1; },
    cancelAnimationFrame() {},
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
    assert.equal(input.value, `Legacy ${id}`, 'failed request changed preset text');
    assert.equal(button.disabled, false, 'failed request did not recover controls');
    assert.equal(error.textContent, 'simulated device error');
  }

  mode.value = 'hq'; await mode.emit('change');
  assert.equal(input.value, 'Hello.');
  let release;
  const held = new Promise(resolve => { release = resolve; });
  fetchBehavior = async url => url === '/api/speak-text'
    ? held : response(metricsBase);
  const before = calls.length;
  const firstClick = button.emit('click');
  input.value = 'Changed while busy'; await input.emit('input');
  const secondClick = button.emit('click');
  assert.equal(button.disabled, true);
  assert.equal(mode.disabled, true);
  assert.equal(input.disabled, true);
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(calls.filter(call => call.url === '/api/speak-text').length, 1);
  release(response(makeWav(), {run: '99'}));
  await Promise.all([firstClick, secondClick]);
  assert.equal(calls[before].options.method, 'POST');
  assert.equal(calls[before].options.headers['Content-Type'],
               'text/plain; charset=us-ascii');
  assert.equal(calls[before].options.body, 'Hello.');
  assert.equal(calls[before + 1].url, '/api/metrics?run=99');
  assert.equal(button.disabled, false);
  assert.equal(input.disabled, false);
  assert.equal(error.hidden, true);
  assert.equal(audio.src, 'blob:test');
  assert.equal(get('waveform-status').textContent, '2 samples');
  assert.equal(get('run-label').textContent, 'Run 99: Hello.');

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
  console.log('web_ui_test: HQ/legacy routing, busy lock, recovery, and WAV contracts PASS');
}

main().catch(error => { console.error(error); process.exitCode = 1; });
