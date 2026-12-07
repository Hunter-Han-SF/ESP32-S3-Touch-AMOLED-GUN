import type { Cue } from './state.ts';

const audioFiles = {
  'shot-deagle': new URL('../../assets/audio/shot-deagle.wav', import.meta.url),
  'shot-glock': new URL('../../assets/audio/shot-glock.wav', import.meta.url),
  'shot-1911': new URL('../../assets/audio/shot-1911.wav', import.meta.url),
  'shot-revolver': new URL('../../assets/audio/shot-revolver.wav', import.meta.url),
  'slide-pull-steel': new URL('../../assets/audio/slide-pull-steel.wav', import.meta.url),
  'slide-release-steel': new URL('../../assets/audio/slide-release-steel.wav', import.meta.url),
  'slide-pull-glock': new URL('../../assets/audio/slide-pull-glock.wav', import.meta.url),
  'slide-release-glock': new URL('../../assets/audio/slide-release-glock.wav', import.meta.url),
  'slide-pull-deagle': new URL('../../assets/audio/slide-pull-deagle.wav', import.meta.url),
  'slide-release-deagle': new URL('../../assets/audio/slide-release-deagle.wav', import.meta.url),
  'mag-out-steel': new URL('../../assets/audio/mag-out-steel.wav', import.meta.url),
  'mag-in-steel': new URL('../../assets/audio/mag-in-steel.wav', import.meta.url),
  'mag-out-poly': new URL('../../assets/audio/mag-out-poly.wav', import.meta.url),
  'mag-in-poly': new URL('../../assets/audio/mag-in-poly.wav', import.meta.url),
  'dry-1911': new URL('../../assets/audio/dry-1911.wav', import.meta.url),
  'dry-poly': new URL('../../assets/audio/dry-poly.wav', import.meta.url),
  'dry-revolver': new URL('../../assets/audio/dry-revolver.wav', import.meta.url),
  'rev-open': new URL('../../assets/audio/rev-open.wav', import.meta.url),
  'rev-load': new URL('../../assets/audio/rev-load.wav', import.meta.url),
  'rev-close': new URL('../../assets/audio/rev-close.wav', import.meta.url),
  'rev-step': new URL('../../assets/audio/rev-step.wav', import.meta.url),
};

type AudioKey = keyof typeof audioFiles;
const voiceByModel: Record<string, number> = { 'desert-eagle': 0, 'glock-17': 1, '1911': 2, revolver: 3 };

const uiProfiles: Record<'full' | 'spread' | 'close' | 'switch', [number, number, number, number]> = {
  full: [0.13, 510, 0.08, 0.26],
  spread: [0.22, 700, 0.33, 0.20],
  close: [0.12, 620, 0.40, 0.31],
  switch: [0.08, 460, 0.12, 0.17],
};

function makeRng(seed: number) {
  let state = seed >>> 0;
  return () => {
    state = (Math.imul(1664525, state) + 1013904223) >>> 0;
    return state / 2147483648 - 1;
  };
}

interface CueSpec {
  file: AudioKey;
  gain: number;
  rate: number;
}

function resolveRealCue(cue: Cue, variant: number, cycle: number): CueSpec | null {
  const jitter = 1 + ((cycle % 3) - 1) * 0.015;
  const pick = (list: readonly CueSpec[], fallback: CueSpec): CueSpec => list[variant] ?? fallback;
  switch (cue) {
    case 'pulse':
      return pick(
        [
          { file: 'shot-deagle', gain: 1.00, rate: 0.99 * jitter },
          { file: 'shot-glock', gain: 0.72, rate: 1.01 * jitter },
          { file: 'shot-1911', gain: 0.84, rate: 1.00 * jitter },
          { file: 'shot-revolver', gain: 0.98, rate: 1.00 * jitter },
        ],
        { file: 'shot-glock', gain: 0.78, rate: jitter },
      );
    case 'slide':
      return pick(
        [
          { file: 'slide-pull-deagle', gain: 0.94, rate: 1.00 },
          { file: 'slide-pull-glock', gain: 0.78, rate: 1.00 },
          { file: 'slide-pull-steel', gain: 0.86, rate: 1.00 },
          { file: 'rev-open', gain: 0.82, rate: 1.00 },
        ],
        { file: 'slide-pull-steel', gain: 0.85, rate: 1.0 },
      );
    case 'return':
      return pick(
        [
          { file: 'slide-release-deagle', gain: 0.96, rate: 1.00 },
          { file: 'slide-release-glock', gain: 0.80, rate: 1.00 },
          { file: 'slide-release-steel', gain: 0.88, rate: 1.00 },
          { file: 'rev-close', gain: 0.82, rate: 1.00 },
        ],
        { file: 'slide-release-steel', gain: 0.88, rate: 1.0 },
      );
    case 'transfer':
      return pick(
        [
          { file: 'mag-out-steel', gain: 0.85, rate: 0.90 },
          { file: 'mag-out-poly', gain: 0.78, rate: 1.00 },
          { file: 'mag-out-steel', gain: 0.82, rate: 1.00 },
          { file: 'rev-open', gain: 0.84, rate: 1.00 },
        ],
        { file: 'mag-out-steel', gain: 0.82, rate: 1.0 },
      );
    case 'dock':
      return pick(
        [
          { file: 'mag-in-steel', gain: 0.92, rate: 0.90 },
          { file: 'mag-in-poly', gain: 0.82, rate: 1.00 },
          { file: 'mag-in-steel', gain: 0.88, rate: 1.00 },
          { file: 'rev-close', gain: 0.86, rate: 1.00 },
        ],
        { file: 'mag-in-steel', gain: 0.88, rate: 1.0 },
      );
    case 'empty':
      return pick(
        [
          { file: 'dry-1911', gain: 0.82, rate: 0.90 },
          { file: 'dry-poly', gain: 0.76, rate: 1.00 },
          { file: 'dry-1911', gain: 0.80, rate: 1.00 },
          { file: 'dry-revolver', gain: 0.82, rate: 1.00 },
        ],
        { file: 'dry-1911', gain: 0.80, rate: 1.0 },
      );
    case 'dial':
      return { file: 'rev-step', gain: 0.78, rate: 1.00 };
    case 'slot':
      return { file: 'rev-load', gain: 0.82, rate: 0.97 + (cycle % 4) * 0.025 };
    case 'settle':
      return { file: 'rev-close', gain: 0.85, rate: 1.00 };
    default:
      return null;
  }
}

export class ExhibitAudio {
  private context?: AudioContext;
  private master?: GainNode;
  private decoded = new Map<AudioKey, AudioBuffer>();
  private fallbackBuffers = new Map<string, AudioBuffer>();
  private active = new Set<AudioBufferSourceNode>();
  private preloadStarted = false;
  private cycle = 0;
  muted = false;

  unlock() {
    if (!this.context) {
      try {
        this.context = new AudioContext();
        this.master = this.context.createGain();
        this.master.gain.value = 0.82;
        const compressor = this.context.createDynamicsCompressor();
        compressor.threshold.value = -9;
        compressor.knee.value = 12;
        compressor.ratio.value = 6;
        compressor.attack.value = 0.001;
        compressor.release.value = 0.12;
        this.master.connect(compressor);
        compressor.connect(this.context.destination);
      } catch {
        return;
      }
    }
    if (this.context.state === 'suspended') void this.context.resume().catch(() => {});
    if (!this.preloadStarted) {
      this.preloadStarted = true;
      void this.preloadAll();
    }
  }

  private async preloadAll() {
    const context = this.context;
    if (!context || typeof fetch !== 'function') return;
    await Promise.all(
      (Object.keys(audioFiles) as AudioKey[]).map(async name => {
        try {
          const resp = await fetch(audioFiles[name]);
          if (!resp.ok) return;
          const ab = await resp.arrayBuffer();
          const buf = await context.decodeAudioData(ab);
          this.decoded.set(name, buf);
        } catch {
          // Keep synthesized fallback if decode fails
        }
      }),
    );
  }

  private synthesizeBrassClink(variant: number, rr: number): AudioBuffer {
    const context = this.context!;
    const sr = context.sampleRate;
    const len = 0.52;
    const n = Math.round(sr * len);
    const buffer = context.createBuffer(1, n, sr);
    const data = buffer.getChannelData(0);
    const pitch = [0.88, 1.02, 0.94, 1.0][variant] ?? 1.0;
    const times = [0.34 + rr * 0.008, 0.42 + rr * 0.005, 0.48];
    const amps = [0.065, 0.042, 0.022];
    for (let i = 0; i < n; i++) {
      const t = i / sr;
      let val = 0;
      for (let c = 0; c < 3; c++) {
        const tc = t - times[c];
        if (tc >= 0 && tc < 0.05) {
          const env = Math.min(1, tc / 0.0005) * Math.exp(-tc / 0.010);
          val +=
            (Math.sin(2 * Math.PI * 6400 * pitch * tc) * 0.45 +
              Math.sin(2 * Math.PI * 9250 * pitch * tc) * 0.35 +
              Math.sin(2 * Math.PI * 12600 * pitch * tc) * 0.20) *
            env * amps[c];
        }
      }
      data[i] = val;
    }
    return buffer;
  }

  private synthesizeFallback(cue: Cue, variant: number): AudioBuffer {
    const context = this.context!;
    const sr = context.sampleRate;
    if (cue === 'pulse') {
      const n = Math.round(sr * 0.45);
      const buffer = context.createBuffer(1, n, sr);
      const data = buffer.getChannelData(0);
      const rand = makeRng(9170 + variant * 97);
      let lp = 0;
      for (let i = 0; i < n; i++) {
        const t = i / sr;
        const w = rand();
        lp += 0.25 * (w - lp);
        const env = Math.min(1, t / 0.001) * Math.exp(-t / 0.045);
        data[i] = Math.tanh((w * 0.6 + lp * 1.4) * env * 1.5);
      }
      return buffer;
    }
    const [length, base, noise, level] = uiProfiles[cue as keyof typeof uiProfiles] ?? [0.10, 720, 0.35, 0.26];
    const hz = base * [0.86, 0.97, 1.08, 1.2][variant];
    const buffer = context.createBuffer(1, Math.round(sr * length), sr);
    const data = buffer.getChannelData(0);
    let rng = 317 + variant;
    let previous = 0;
    for (let i = 0; i < data.length; i++) {
      const t = i / sr;
      rng = (Math.imul(1664525, rng) + 1013904223) >>> 0;
      const next = rng / 2147483648 - 1;
      const texture = next - previous * 0.63;
      const sine = Math.sin(2 * Math.PI * t * hz * (1 - 0.7 * t));
      const harmonics = 0.31 * Math.sin(2 * Math.PI * t * hz * 2.34);
      const envelope = Math.min(1, t * 760) * Math.pow(1 - t / length, 3);
      data[i] = Math.max(-1, Math.min(1, (sine * (1 - noise) + harmonics + noise * texture) * envelope * level));
      previous = next;
    }
    return buffer;
  }

  private startBuffer(buffer: AudioBuffer, gainValue = 1.0, rate = 1.0) {
    if (!this.context || !this.master) return;
    const voice = this.context.createBufferSource();
    voice.buffer = buffer;
    voice.playbackRate.value = rate;
    const gainNode = this.context.createGain();
    gainNode.gain.value = gainValue;
    voice.connect(gainNode);
    gainNode.connect(this.master);
    this.active.add(voice);
    voice.onended = () => {
      this.active.delete(voice);
      voice.disconnect();
      gainNode.disconnect();
    };
    voice.start();
  }

  play(cue: Cue, modelId: string) {
    if (!this.context || !this.master || this.muted) return;
    const variant = voiceByModel[modelId] ?? 1;
    const rr = this.cycle++;
    const spec = resolveRealCue(cue, variant, rr);
    if (spec) {
      const decodedBuf = this.decoded.get(spec.file);
      if (decodedBuf) {
        this.startBuffer(decodedBuf, spec.gain, spec.rate);
        if (cue === 'pulse' && variant !== 3) {
          const clinkKey = `clink/${variant}/${rr % 3}`;
          let clink = this.fallbackBuffers.get(clinkKey);
          if (!clink) {
            clink = this.synthesizeBrassClink(variant, rr % 3);
            this.fallbackBuffers.set(clinkKey, clink);
          }
          this.startBuffer(clink, 0.85, 1.0);
        }
        return;
      }
    }

    const fbKey = `${cue}/${variant}`;
    let buffer = this.fallbackBuffers.get(fbKey);
    if (!buffer) {
      buffer = this.synthesizeFallback(cue, variant);
      this.fallbackBuffers.set(fbKey, buffer);
    }
    this.startBuffer(buffer, spec?.gain ?? 1.0, 1.0);
  }

  stop() {
    for (const voice of this.active) {
      voice.stop();
      voice.disconnect();
    }
    this.active.clear();
  }
}
