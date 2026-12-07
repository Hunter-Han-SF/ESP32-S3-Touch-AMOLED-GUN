import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { readdir, readFile } from 'node:fs/promises';
import { setImmediate } from 'node:timers/promises';
import { test } from 'node:test';
import { ExhibitAudio } from '../src/audio.ts';

const audioDir = new URL('../../assets/audio/', import.meta.url);
const gestures = [
  ['desert-eagle', 'slide', 'slide-pull-deagle.wav'],
  ['desert-eagle', 'return', 'slide-release-deagle.wav'],
  ['glock-17', 'slide', 'slide-pull-glock.wav'],
  ['glock-17', 'return', 'slide-release-glock.wav'],
  ['1911', 'slide', 'slide-pull-steel.wav'],
  ['1911', 'return', 'slide-release-steel.wav'],
  ['revolver', 'dial', 'rev-step.wav'],
];

function wavChunk(wav, name) {
  for (let at = 12; at + 8 <= wav.length;) {
    const length = wav.readUInt32LE(at + 4);
    const end = at + 8 + length;
    assert.ok(end <= wav.length);
    if (wav.toString('ascii', at, at + 4) === name) return wav.subarray(at + 8, end);
    at = end + (length % 2);
  }
  assert.fail(`Missing WAV chunk ${name}`);
}

test('gesture WAVs have distinct PCM, prompt attacks and bounded natural tails', async () => {
  const hashes = new Set();
  for (const [, cue, file] of gestures) {
    const wav = await readFile(new URL(file, audioDir));
    assert.equal(wav.toString('ascii', 0, 4), 'RIFF', file);
    assert.equal(wav.toString('ascii', 8, 12), 'WAVE', file);
    assert.equal(wav.readUInt32LE(4) + 8, wav.length, file);
    const format = wavChunk(wav, 'fmt ');
    assert.equal(format.readUInt16LE(0), 1, `${file} uses PCM`);
    assert.equal(format.readUInt16LE(2), 1, `${file} is mono`);
    assert.equal(format.readUInt32LE(4), 32000, file);
    assert.equal(format.readUInt16LE(14), 16, file);
    const pcm = wavChunk(wav, 'data');
    hashes.add(createHash('sha256').update(pcm).digest('hex'));
    const abs = Array.from({ length: pcm.length / 2 }, (_, i) => Math.abs(pcm.readInt16LE(i * 2)));
    const durationMs = abs.length / 32;
    assert.ok(durationMs >= 25 && durationMs <= 250, file);
    assert.equal(abs[0], 0, file);
    assert.equal(abs.at(-1), 0, file);
    const peak = Math.max(...abs);
    assert.ok(peak > 0.6 * 32768 && peak < 0.99 * 32768, file);
    const audible = sample => sample > peak * 0.03;
    assert.ok(abs.findIndex(audible) <= 12 * 32, `${file} leading silence`);
    assert.ok(abs.length - 1 - abs.findLastIndex(audible) <= 45 * 32, `${file} trailing silence`);
    if (cue === 'dial') {
      const strike = sample => sample > peak * 0.2;
      assert.ok(durationMs <= 55, 'one detent and its decay');
      assert.ok(abs.findLastIndex(strike) - abs.findIndex(strike) <= 12 * 32, 'one isolated attack');
    }
  }
  assert.equal(hashes.size, gestures.length);
});

test('gesture events start one native-rate voice, reuse decoded audio and respect mute', async t => {
  const names = (await readdir(audioDir)).filter(name => name.endsWith('.wav'));
  const bytesByName = new Map(await Promise.all(names.map(async name => {
    const bytes = await readFile(new URL(name, audioDir));
    return [name, bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength)];
  })));
  const nameByBytes = new Map([...bytesByName].map(([name, bytes]) => [bytes, name]));
  const requests = [];
  const decoded = [];
  const started = [];
  const stopped = [];
  const network = Promise.withResolvers();
  t.mock.method(globalThis, 'fetch', async url => {
    const name = new URL(url).pathname.split('/').at(-1);
    requests.push(name);
    await network.promise;
    return { ok: bytesByName.has(name), arrayBuffer: async () => bytesByName.get(name) };
  });

  const node = () => ({ connect() {}, disconnect() {} });
  const originalContext = Object.getOwnPropertyDescriptor(globalThis, 'AudioContext');
  t.after(() => {
    if (originalContext) Object.defineProperty(globalThis, 'AudioContext', originalContext);
    else delete globalThis.AudioContext;
  });
  globalThis.AudioContext = class {
    state = 'running';
    sampleRate = 32000;
    destination = node();
    createGain() { return { ...node(), gain: {} }; }
    createDynamicsCompressor() {
      return { ...node(), threshold: {}, knee: {}, ratio: {}, attack: {}, release: {} };
    }
    createBuffer(_channels, length) { return { getChannelData: () => new Float32Array(length) }; }
    async decodeAudioData(bytes) {
      const name = nameByBytes.get(bytes);
      decoded.push(name);
      return { name };
    }
    createBufferSource() {
      return { ...node(), playbackRate: {}, start() { started.push(this); }, stop() { stopped.push(this); } };
    }
  };

  const audio = new ExhibitAudio();
  const play = ([model, cue]) => audio.play(cue, model);
  play(gestures[0]);
  assert.equal(started.length, 0);
  audio.unlock();
  audio.unlock();
  play(gestures[0]);
  play(gestures[0]);
  assert.equal(started.length, 2);
  assert.equal(started[0].buffer, started[1].buffer, 'cold-cache feedback is reused');
  audio.muted = true;
  network.resolve();
  await setImmediate();
  assert.deepEqual([...requests].sort(), names.sort(), 'each shipped WAV is fetched once');
  assert.deepEqual([...decoded].sort(), names, 'each WAV is decoded once');
  for (const gesture of gestures) play(gesture);
  assert.equal(started.length, 2, 'decoding and muted events both stay silent');

  audio.muted = false;
  for (const gesture of gestures) {
    const before = started.length;
    play(gesture);
    play(gesture);
    assert.equal(started.length, before + 2, gesture[2]);
    assert.equal(started[before].buffer.name, gesture[2]);
    assert.equal(started[before].buffer, started[before + 1].buffer);
    assert.equal(started[before].playbackRate.value, 1);
  }
  assert.equal(requests.length, names.length);
  assert.equal(decoded.length, names.length);
  audio.stop();
  assert.deepEqual(stopped, started);
});
