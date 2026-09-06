#!/usr/bin/env node
'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');

class FakeSource {
  constructor(context) {
    this.context = context;
    this.playbackRate = {value: 1};
    this.onended = null;
    this.stopped = false;
    this.disconnected = false;
  }
  connect(destination) { assert.equal(destination, this.context.destination); }
  disconnect() { this.disconnected = true; }
  start(when, offset, duration) {
    assert.equal(when, 0);
    this.offset = offset;
    this.duration = duration;
    this.startedAt = this.context.currentTime;
  }
  stop() { this.stopped = true; }
}

class FakeAudioContext {
  constructor() {
    this.currentTime = 0;
    this.state = 'suspended';
    this.destination = {};
    this.sources = [];
    FakeAudioContext.latest = this;
  }
  resume() { this.state = 'running'; return Promise.resolve(); }
  close() { this.state = 'closed'; return Promise.resolve(); }
  createBuffer(channels, length, sampleRate) {
    assert.equal(channels, 1);
    const data = new Float32Array(length);
    return {length, sampleRate, getChannelData(channel) { assert.equal(channel, 0); return data; }};
  }
  createBufferSource() {
    const source = new FakeSource(this);
    this.sources.push(source);
    return source;
  }
  advance(seconds) {
    this.currentTime += seconds;
    for (const source of this.sources) {
      if (source.stopped || !source.onended || source.duration == null) continue;
      const wallDuration = source.duration / source.playbackRate.value;
      if (this.currentTime - source.startedAt >= wallDuration) {
        const ended = source.onended;
        source.onended = null;
        ended();
      }
    }
  }
}

function arrayBuffer(buffer) {
  return buffer.buffer.slice(buffer.byteOffset, buffer.byteOffset + buffer.byteLength);
}

async function main() {
  const sandbox = {console, Float32Array, Uint8Array, DataView, Math, Promise};
  sandbox.window = sandbox;
  vm.runInNewContext(fs.readFileSync('prototypes/player.js', 'utf8'), sandbox,
    {filename: 'prototypes/player.js'});
  const API = sandbox.PrototypePlayer;
  const fixture = JSON.parse(fs.readFileSync('prototypes/fixtures/hello.json', 'utf8'));
  const wav = fs.readFileSync('prototypes/fixtures/hello.wav');

  const parsed = API.parseAndVerifyWav(arrayBuffer(wav), fixture);
  assert.equal(parsed.samples.length, 22720);
  assert.equal(parsed.sampleRate, 16000);
  assert.equal(parsed.duration, 1.42);
  assert.equal(API.crc32(parsed.pcm), '9652986c');
  assert.notEqual(parsed.samples[0], undefined, 'PCM begins without an injected fade');

  assert.throws(() => API.parseAndVerifyWav(arrayBuffer(wav), {...fixture, samples: 2}),
    /sample count/);
  assert.throws(() => API.parseAndVerifyWav(arrayBuffer(wav), {...fixture, pcm_crc32: '00000000'}),
    /checksum/);
  const truncated = arrayBuffer(wav.subarray(0, wav.length - 2));
  assert.throws(() => API.parseAndVerifyWav(truncated, fixture), /truncated/);

  const signal = API.analyzeSignal(parsed);
  assert.equal(signal.peaks.length, 256);
  assert.equal(signal.spectrum.length, 96 * 32);
  assert.ok(signal.peaks.some(value => value > 0));
  assert.ok(signal.spectrum.some(value => value > 0));
  assert.ok(signal.spectrum.every(value => value >= 0 && value <= 1));

  let changes = 0;
  const host = {AudioContext: FakeAudioContext};
  const player = new API.Player({host, onChange() { changes++; }});
  player.load(signal, '/fixture.wav');
  await player.play(0);
  const context = FakeAudioContext.latest;
  assert.equal(context.state, 'running', 'first gesture resumes AudioContext');
  assert.equal(context.sources[0].offset, 0, 'full playback starts on the first sample');
  assert.equal(context.sources[0].duration, 1.42);
  assert.equal(context.sources[0].buffer.getChannelData(0)[0], signal.samples[0]);

  context.advance(0.2);
  assert.equal(player.currentPosition(), 0.2);
  const first = context.sources[0];
  await player.seek(0.35, true);
  assert.equal(first.stopped, true);
  assert.equal(first.disconnected, true);
  assert.equal(context.sources[1].offset, 0.35);
  assert.equal(player.currentPosition(), 0.35);

  for (let i = 0; i < 12; i++) await player.seek(i / 20, true);
  assert.equal(context.sources.filter(source => !source.stopped && source.onended).length, 1,
    'repeated seeks retain one active source');
  const beforeRate = player.currentPosition();
  await player.setRate(2);
  context.advance(0.1);
  assert.ok(Math.abs(player.currentPosition() - (beforeRate + 0.2)) < 1e-9,
    'AudioContext clock includes playback rate within one nanosecond');

  await player.setRate(1);
  await player.audition(0.25);
  const slice = context.sources.at(-1);
  assert.equal(slice.offset, 0.25);
  assert.ok(Math.abs(slice.duration - 0.42) < 1e-9, 'audition duration is 0.42 seconds within one nanosecond');
  context.advance(0.42);
  assert.equal(player.playing, false);
  assert.ok(Math.abs(player.currentPosition() - 0.67) < 1e-9, 'audition ends at 0.67 seconds within one nanosecond');

  await player.seek(signal.duration, false);
  await player.play();
  assert.equal(context.sources.at(-1).offset, 0, 'Play after the end restarts full Hello');
  player.pause();
  assert.ok(changes > 10, 'state changes are observable without an internal animation loop');
  console.log('prototype_player_test: fixture verification, analysis, clocked seek/replay, slice, and restart PASS');
}

main().catch(error => { console.error(error); process.exitCode = 1; });
