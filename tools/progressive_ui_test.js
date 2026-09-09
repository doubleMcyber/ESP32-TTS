#!/usr/bin/env node
'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const tick = () => new Promise(resolve => setImmediate(resolve));
const playerSource = fs.readFileSync('prototypes/player.js', 'utf8');
const liveSource = fs.readFileSync('prototypes/live.js', 'utf8');
const fixture = JSON.parse(fs.readFileSync('prototypes/fixtures/hello.json', 'utf8'));
const fixtureWav = fs.readFileSync('prototypes/fixtures/hello.wav');
const nonce = '0123456789abcdef';

async function browser() {
  const nodes = new Map(), events = new Map();
  const document = {hidden: false, body: {dataset: {}}, addEventListener() {}, getElementById(id) {
    if (!nodes.has(id)) nodes.set(id, {value: id === 'speech-text' ? 'Hello.' : '1', checked: true,
      hidden: true, textContent: '', addEventListener() {}, setPointerCapture() {}});
    return nodes.get(id);
  }};
  let controller, readerCancelled = false;
  const sandbox = {document, Uint8Array, Float32Array, DataView, TextDecoder, Math, Promise, Blob,
    atob, AbortController, performance, setTimeout, clearTimeout,
    URL: {createObjectURL() { return 'blob:verified'; }, revokeObjectURL() {}},
    matchMedia() { return {matches: true, addEventListener() {}}; },
    requestAnimationFrame() { return 1; }, cancelAnimationFrame() {},
    addEventListener(name, fn) { events.set(name, fn); },
    createPrototypeView() { return {draw() {}, destroy() {}}; },
    async fetch(path, options) {
      if (path.endsWith('/status')) return {ok: true, json: async () => ({available: true})};
      assert.equal(options.headers.Accept, 'application/x-ndjson');
      const body = new ReadableStream({start(value) { controller = value; }, cancel() { readerCancelled = true; }});
      options.signal.addEventListener('abort', () => controller.error(new DOMException('Aborted', 'AbortError')));
      return new Response(body, {headers: {'Content-Type': 'application/x-ndjson'}});
    }};
  sandbox.window = sandbox;
  vm.runInNewContext(playerSource, sandbox);
  let loads = 0, plays = 0;
  sandbox.PrototypePlayer.Player = class {
    constructor() { this.playing = false; }
    activate() { return Promise.resolve(); }
    pause() { this.playing = false; }
    currentPosition() { return 0; }
    load() { loads++; }
    play() { plays++; this.playing = true; return Promise.resolve(); }
    destroy() {}
  };
  vm.runInNewContext(liveSource, sandbox);
  await tick();
  return {sandbox, nodes, events, get loads() { return loads; }, get plays() { return plays; },
    get cancelled() { return readerCancelled; },
    start() { return sandbox.prototypeApp.generate(); },
    async send(event, fragment = false) {
      const bytes = Buffer.from(typeof event === 'string' ? event : JSON.stringify(event) + '\n');
      for (let offset = 0; offset < bytes.length;) {
        const size = fragment ? [1, 2, 7, 113, 1024][offset % 5] : bytes.length;
        controller.enqueue(bytes.subarray(offset, offset + size)); offset += size;
      }
      await tick();
    }, close() { controller.close(); }, get state() { return sandbox.prototypeApp.state; }};
}

function recording(API, frames = fixture.frames) {
  const wav = frames === fixture.frames ? Buffer.from(fixtureWav) : Buffer.alloc(44 + frames * 320);
  if (frames !== fixture.frames) {
    fixtureWav.copy(wav, 0, 0, 44); wav.writeUInt32LE(wav.length - 8, 4); wav.writeUInt32LE(frames * 320, 40);
    for (let i = 0; i < frames * 160; i++) wav.writeInt16LE(Math.round(Math.sin(i * Math.PI / 8) * (i < 1000 ? 400 : 20000)), 44 + i * 2);
  }
  const pcm = wav.subarray(44);
  const metadata = {...fixture, phrase: 'Hello.', nonce, firmware_commit: 'test-firmware',
    frames, samples: frames * 160, elapsed_us: 1234567, pcm_crc32: API.crc32(pcm)};
  return {metadata, pcm, audio_base64: wav.toString('base64')};
}
const begin = (r, progressive = true) => ({type: 'begin', metadata: {nonce, phrase: r.metadata.phrase,
  firmware_commit: r.metadata.firmware_commit, sample_rate: 16000, ...(progressive ? {progressive_pcm: true} : {})}});
const stage = r => ({type: 'stage', nonce, stage: 'acoustic_complete', frames: r.metadata.frames,
  samples: r.metadata.samples, elapsed_us: 400000});
const block = (r, offset = 0, end = r.pcm.length / 2) => ({type: 'pcm', nonce, offset,
  pcm_base64: r.pcm.subarray(offset * 2, end * 2).toString('base64')});
const complete = r => ({type: 'complete', metadata: r.metadata, audio_base64: r.audio_base64});

async function main() {
  const app = await browser(), API = app.sandbox.PrototypePlayer, r = recording(API, 294);
  const pending = app.start();
  assert.equal(app.state.stage, 'preparing');
  await app.send(begin(r), true); assert.equal(app.state.stage, 'acoustic');
  await app.send(stage(r), true); assert.equal(app.state.stage, 'vocoder');
  assert.equal(app.state.duration, 2.94);
  await app.send(block(r, 0, 1000), true);
  const partial = app.state.signal, earlier = partial.spectrum.slice(0, partial.availableFrames * 32);
  assert.ok(partial.availableFrames > 0 && partial.availableFrames < 96);
  assert.equal(partial.spectrum.slice(earlier.length).some(x => x !== 0), false, 'future windows stay uncomputed');
  assert.equal(app.state.reducedMotion, true, 'incoming data still advances under reduced motion');
  assert.equal(app.loads + app.plays, 0, 'partial PCM never enters the player');
  await app.send(block(r, 1000), true);
  assert.deepEqual(partial.spectrum.slice(0, earlier.length), earlier, 'louder later PCM cannot change earlier terrain');
  assert.equal(partial.availableFrames, 96);
  await app.send(complete(r), true);
  assert.equal(app.loads + app.plays, 0, 'terminal payload must reach clean EOF before playback');
  app.close(); await pending;
  assert.equal(app.state.phase, 'ready'); assert.equal(app.loads, 1); assert.equal(app.plays, 1);
  assert.equal(app.state.signal, partial, 'final validation keeps the exact terrain object');
  const oneShot = new API.ProgressiveSignal(r.metadata.samples).append(0, r.pcm);
  assert.deepEqual(partial.spectrum, oneShot.spectrum, 'fragmented and complete analysis produce identical terrain');
  const window = new API.ProgressiveSignal(160);
  window.append(0, r.pcm.subarray(0, 126)); assert.equal(window.availableFrames, 0);
  window.append(63, r.pcm.subarray(126, 128)); assert.equal(window.availableFrames, 1, 'first window waits for its 64 real samples');

  const cases = [
    ['wrong nonce', [begin(r), stage(r), {...block(r), nonce: 'ffffffffffffffff'}]],
    ['offset gap', [begin(r), stage(r), {...block(r), offset: 1}]],
    ['PCM before stage', [begin(r), block(r)]],
    ['oversized frames', [begin(r), {...stage(r), frames: 295, samples: 47200}]],
    ['duplicate stage', [begin(r), stage(r), stage(r)]],
    ['invalid base64', [begin(r), stage(r), {...block(r), pcm_base64: '!'}]],
    ['truncated stream', [begin(r), stage(r), block(r, 0, 1000)]],
    ['truncated record', [begin(r), '{"type":']],
    ['missing PCM', [begin(r), stage(r), block(r, 0, 1000), complete(r)]],
    ['CRC mismatch', [begin(r), stage(r), block(r), complete({...r, metadata: {...r.metadata, pcm_crc32: '00000000'}})]],
    ['changed prefix', [begin(r), stage(r), {...block(r), pcm_base64: Buffer.alloc(r.pcm.length).toString('base64')}, complete(r)]],
    ['terminal duplicate', [begin(r), stage(r), block(r), complete(r), complete(r)]],
    ['server error', [begin(r), stage(r), block(r, 0, 1000), {type: 'error', error: 'Device capture failed', status: 502}]],
    ['record limit', [begin(r), ' '.repeat(131073)]],
    ['unknown event', [begin(r), {type: 'surprise', nonce}]]
  ];
  for (const [name, records] of cases) {
    const bad = await browser(), task = bad.start();
    for (const event of records) { if (!bad.cancelled) await bad.send(event); }
    if (!bad.cancelled) bad.close();
    await task;
    assert.equal(bad.state.phase, 'error', name); assert.equal(bad.state.signal, null, name + ' clears partial terrain');
    assert.equal(bad.loads + bad.plays, 0, name + ' never plays');
  }
  const old = await browser(), oldTask = old.start();
  await old.send(begin(r, false)); await old.send(block(r));
  assert.equal(old.state.stage, 'waiting'); assert.equal(old.state.signal, null);
  await old.send(complete(r)); old.close(); await oldTask;
  assert.equal(old.state.phase, 'ready', 'buffered firmware still verifies and plays');
  const retry = old.start(); await old.send({type: 'error', error: 'Retry rejected', status: 409}); await retry;
  assert.equal(old.state.signal, null, 'failed retry clears the previous sculpture');
  const aborted = await browser(), abortedTask = aborted.start();
  await aborted.send(begin(r)); aborted.events.get('pagehide')({persisted: false}); await abortedTask;
  assert.equal(aborted.loads + aborted.plays, 0, 'page disposal aborts and suppresses autoplay');
  console.log('progressive_ui_test: fragmented 294-frame stream, stable windows, final PCM integrity, 15 failure paths, buffered firmware, retry, and abort PASS');
}
main().catch(error => { console.error(error); process.exitCode = 1; });
