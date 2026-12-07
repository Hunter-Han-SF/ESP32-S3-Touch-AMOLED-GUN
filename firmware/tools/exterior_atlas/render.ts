import { Euler, MathUtils, Quaternion } from 'three';
import { createExhibitSelector, type Exhibit } from '../../../web/src/models.ts';
import { ExhibitScene } from '../../../web/src/scene.ts';
import { catalog, ExhibitState } from '../../../web/src/state.ts';
import '../../../web/src/style.css';

const WIDTH = 480, HEIGHT = 320, SCALE = 1.5;
// ExhibitScene approaches the spread with rate 10 (the camera framing follows at 12).
const SPREAD_RATE = 10;
// FireEffects own LCG seed, reset before every shot for reproducible resumes.
const FIRE_RNG_SEED = 0x17049;
// Everything in ExhibitState/ExhibitScene/FireEffects measures `now` in
// performance.now() milliseconds while dt stays in seconds, exactly like the
// web app's rAF loop. Sequences start at T0 so lastTime is realistic.
const T0 = 1000;
// Minimum max-channel difference for two frames to count as "different".
const DIFF_MIN = 8;

type Frame = {
  model: number; kind: string; kindId: number | null; pitch: number; yaw: number;
  step: number; variant: number; path: string; probe: boolean; reference: boolean;
};
type Tables = {
  shotAges: number[]; shotTickMs: number; shotFullSteps: number; shotLastFirst: number;
  swapAges: number[]; slotsPhases: number[]; slideLevels: number; slideLockQ8: number;
  swayQ8: number[]; spreadLevels: number; dialSubsteps: number;
};
type Result = { count: number; bytes: number; quality: number; output: string };
type Plan = {
  width: number; height: number; models: string[]; selectorPitch: number; pilot: boolean;
  tables: Tables; entries: Frame[]; key: string; saved: number[]; pngDirectory: string;
  result?: Result;
};
type Job = { key: string; frames: { index: number; frame: Frame }[] };

const button = document.querySelector<HTMLButtonElement>('#export')!;
const status = document.querySelector<HTMLOutputElement>('#status')!;
const progress = document.querySelector<HTMLProgressElement>('#progress')!;
const preview = document.querySelector<HTMLCanvasElement>('#preview')!.getContext('2d', { alpha: false })!;

function layer(width = WIDTH * SCALE, height = HEIGHT * SCALE, alpha = false, readback = false) {
  const canvas = new OffscreenCanvas(width, height);
  const ctx = canvas.getContext('2d', { alpha, willReadFrequently: readback });
  if (!ctx) throw new Error('Canvas 2D is unavailable');
  ctx.imageSmoothingEnabled = true;
  ctx.imageSmoothingQuality = 'high';
  return ctx;
}

function radial(ctx: OffscreenCanvasRenderingContext2D, x: number, y: number, rx: number, ry: number,
                stops: [number, string][]) {
  ctx.save();
  ctx.translate(x, y);
  ctx.scale(rx, ry);
  const gradient = ctx.createRadialGradient(0, 0, 0, 0, 0, 1);
  for (const [at, color] of stops) gradient.addColorStop(at, color);
  ctx.fillStyle = gradient;
  ctx.fillRect(-1, -1, 2, 2);
  ctx.restore();
}

function backdrop(model: string, selecting: boolean) {
  // Match .screen-bg on the 480px square, then crop the firmware's stage row.
  const palette = document.querySelector<HTMLElement>('#palette')!;
  palette.dataset.model = model;
  palette.dataset.selecting = String(selecting);
  const css = getComputedStyle(palette);
  const color = (name: string) => css.getPropertyValue(`--light-${name}`).trim();
  const top = selecting ? 0 : 80;
  const cx = WIDTH * .46, cy = WIDTH * parseFloat(color('y')) / 100;
  const ctx = layer();
  ctx.scale(SCALE, SCALE);
  ctx.translate(0, -top);
  // CSS ellipse farthest-corner has the farthest-side aspect ratio and touches the farthest corner.
  radial(ctx, cx, cy, Math.SQRT2 * Math.max(cx, WIDTH - cx), Math.SQRT2 * Math.max(cy, WIDTH - cy),
    [[0, color('center')], [.27, color('mid')], [.56, color('spill')], [.84, '#292d2d'], [1, '#1d2021']]);
  const angle = MathUtils.degToRad(155), dx = Math.sin(angle), dy = -Math.cos(angle);
  const half = WIDTH * (Math.abs(dx) + Math.abs(dy)) / 2;
  const gloss = ctx.createLinearGradient(WIDTH / 2 - dx * half, WIDTH / 2 - dy * half,
    WIDTH / 2 + dx * half, WIDTH / 2 + dy * half);
  gloss.addColorStop(0, '#f2efdf0c');
  gloss.addColorStop(.28, '#f2efdf00');
  gloss.addColorStop(.76, '#090b0b00');
  gloss.addColorStop(1, '#090b0b40');
  ctx.fillStyle = gloss;
  ctx.fillRect(0, 0, WIDTH, WIDTH);

  // .stage::before sits 4% above the stage bottom, spans 66% x 11%, and has a 3px CSS blur.
  const shadow = layer(WIDTH * SCALE, HEIGHT * SCALE, true);
  shadow.scale(SCALE, SCALE);
  radial(shadow, WIDTH / 2, HEIGHT * (1 - .04 - .055), WIDTH * .33, HEIGHT * .055,
    [[0, '#0b0d0d66'], [.5, '#181b1b33'], [1, '#181b1b00']]);
  ctx.resetTransform();
  ctx.filter = `blur(${3 * SCALE}px)`;
  ctx.drawImage(shadow.canvas, 0, 0);
  return ctx.canvas;
}

function createPainter() {
  const world = document.querySelector<HTMLElement>('#world')!;
  // ExhibitScene applies the web device pixel ratio internally. Keep 3:2 framing at every DPR.
  const dpr = Math.min(window.devicePixelRatio, 1.65);
  const unit = Math.ceil(HEIGHT * SCALE / (2 * dpr));
  world.style.width = `${3 * unit}px`;
  world.style.height = `${2 * unit}px`;
  const scene = new ExhibitScene(world);
  const canvas = world.querySelector('canvas')!;
  const gl = canvas.getContext('webgl2')!;
  if (canvas.width < WIDTH * SCALE || canvas.height < HEIGHT * SCALE) throw new Error('WebGL supersampling failed');
  const exhibits = new Map<string, Exhibit>();
  const choose = createExhibitSelector((model, load) => {
    if (load.status === 'ready') {
      exhibits.set(model.id, load.exhibit);
      scene.show(model, load.exhibit, false);
    }
    if (load.status === 'error') throw load.error;
  });
  let state = new ExhibitState();
  let selecting = false;
  const observation = new Quaternion(), angles = new Euler(0, 0, 0, 'YXZ');
  const backgrounds = new Map<string, OffscreenCanvas>();
  const composite = layer(), final = layer(WIDTH, HEIGHT, false, true);
  const silhouette = new OffscreenCanvas(48, 32).getContext('2d', { willReadFrequently: true })!;
  const snapshots = new Map<string, ImageData>();
  const observe = (pitch: number, yaw: number) => {
    observation.setFromEuler(angles.set(MathUtils.degToRad(pitch), MathUtils.degToRad(yaw), 0, 'YXZ'));
  };
  const draw = (now: number, dt: number, reduced: boolean, drag = 0, detent = false) => {
    scene.draw(state, observation, drag, detent, now, dt, reduced);
    if (gl.isContextLost()) throw new Error('WebGL context lost. Reload to resume the export.');
  };
  return {
    scene,
    get state() { return state; },
    retracted: () => (state as unknown as { retractedSlides: boolean[] }).retractedSlides,
    async begin(model: number) {
      // A fresh state plus scene.show resets every lerp exactly like switching
      // models in the web app does.
      state = new ExhibitState();
      state.index = model;
      await choose(state.model);
      scene.show(state.model, exhibits.get(state.model.id)!, false);
    },
    snap(pitch: number, yaw: number, selectorPitch: number) {
      // The selector's pitch is a directory marker. Both its geometry and its camera use the default view.
      selecting = pitch === selectorPitch;
      if (selecting) state.openSelector(0);
      observe(selecting ? 0 : pitch, yaw);
      draw(0, 0, true);
    },
    release() {
      if (selecting) state.cancelSelection();
      selecting = false;
    },
    draw,
    async capture(modelId: string, path: string, display: boolean, checkSilhouette: boolean,
                  snapshotKey?: string) {
      if (checkSilhouette) {
        silhouette.clearRect(0, 0, 48, 32);
        silhouette.drawImage(canvas, 0, 0, 48, 32);
        const rgba = silhouette.getImageData(0, 0, 48, 32).data;
        if (!rgba.some((value, i) => i % 4 === 3 && value > 127)) throw new Error(`Empty model in ${path}`);
      }
      const name = selecting ? 'selector' : modelId;
      if (!backgrounds.has(name)) backgrounds.set(name, backdrop(state.model.id, selecting));
      composite.drawImage(backgrounds.get(name)!, 0, 0);
      composite.drawImage(canvas, 0, 0, composite.canvas.width, composite.canvas.height);
      final.drawImage(composite.canvas, 0, 0, WIDTH, HEIGHT);
      if (snapshotKey) snapshots.set(snapshotKey, final.getImageData(0, 0, WIDTH, HEIGHT));
      if (display) preview.drawImage(final.canvas, 0, 0);
      return final.canvas.convertToBlob({ type: 'image/png' });
    },
    snapshot: (key: string) => snapshots.get(key),
  };
}
type Painter = ReturnType<typeof createPainter>;

// XVIEW runs before SPREAD so the spread self-check can use it as a reference.
const KIND_ORDER = ['view', 'picker', 'xview', 'shot', 'last', 'swap', 'slots', 'slide', 'sway', 'dial', 'spread', 'probe'];

const viewKey = (model: number, pitch: number, yaw: number) => `view/${model}/${pitch}/${yaw}`;
const xviewKey = (model: number) => `xview/${model}/0/0`;

function buildJobs(plan: Plan): Job[] {
  const jobs: Job[] = [];
  const byKey = new Map<string, Job>();
  plan.entries.forEach((frame, index) => {
    // Entries of one animation sequence share a job so the whole take is
    // rendered once and only unsaved steps are uploaded.
    const key = frame.probe
      ? `probe/${frame.model}/${frame.step}`
      : `${frame.model}/${frame.kind}/${frame.pitch}/${frame.yaw}/${frame.kind === 'swap' ? frame.variant : 0}`;
    let job = byKey.get(key);
    if (!job) {
      job = { key, frames: [] };
      jobs.push(job);
      byKey.set(key, job);
    }
    job.frames.push({ index, frame });
  });
  for (const job of jobs) {
    job.frames.sort((a, b) => a.frame.step - b.frame.step || a.frame.variant - b.frame.variant);
  }
  // Capture the default and representative frames for every model first.
  return jobs.sort((a, b) => {
    const reference = Number(b.frames.some(f => f.frame.reference)) - Number(a.frames.some(f => f.frame.reference));
    return reference || KIND_ORDER.indexOf(a.frames[0].frame.kind) - KIND_ORDER.indexOf(b.frames[0].frame.kind)
      || a.frames[0].frame.model - b.frames[0].frame.model;
  });
}

// Maximum per-pixel channel difference inside the given region (exclusive bounds).
function maxDiffRegion(a: ImageData, b: ImageData, x0: number, y0: number, x1: number, y1: number) {
  let maxDiff = 0;
  for (let y = Math.max(0, y0); y < Math.min(HEIGHT, y1); y += 1) {
    for (let x = Math.max(0, x0); x < Math.min(WIDTH, x1); x += 1) {
      const i = (y * WIDTH + x) * 4;
      const diff = Math.max(Math.abs(a.data[i] - b.data[i]),
        Math.abs(a.data[i + 1] - b.data[i + 1]), Math.abs(a.data[i + 2] - b.data[i + 2]));
      if (diff > maxDiff) maxDiff = diff;
    }
  }
  return maxDiff;
}

function assertDiffers(diff: number, what: string) {
  if (!(diff > DIFF_MIN)) {
    throw new Error(`Self-check failed, frames are too similar (${diff}): ${what}`);
  }
}

async function renderJob(paint: Painter, job: Job, plan: Plan, display: (frame: Frame) => boolean,
                         saved: Set<number>): Promise<{ index: number; blob: Blob }[]> {
  const t = plan.tables;
  const first = job.frames[0].frame;
  const { model, pitch, yaw } = first;
  const modelId = catalog[model].id;
  const bySlot = new Map(job.frames.map(({ index, frame }) => [`${frame.step}/${frame.variant}`, { index, frame }]));
  const grabs = new Map<string, Promise<Blob>>();
  const grab = (step: number, variant: number, snapshotKey?: string) => {
    const slot = bySlot.get(`${step}/${variant}`);
    if (!slot || grabs.has(`${step}/${variant}`)) return;
    grabs.set(`${step}/${variant}`, paint.capture(modelId, slot.frame.path,
      display(slot.frame), slot.frame.reference, snapshotKey));
  };

  if (first.probe) {
    // Revolver hero with the cylinder advanced `step` chambers, settled.
    await paint.begin(model);
    paint.state.cylinderSteps = first.step;
    paint.snap(0, 0, plan.selectorPitch);
    for (let i = 1; i <= 8; i += 1) paint.draw(T0 + i * 100, 0.1, false);
    grab(first.step, 0);
  } else if (first.kind === 'view' || first.kind === 'picker') {
    await paint.begin(model);
    paint.snap(pitch, yaw, plan.selectorPitch);
    grab(first.step, first.variant,
      first.kind === 'view' ? viewKey(model, pitch, yaw) : undefined);
    paint.release();
  } else if (first.kind === 'xview') {
    await paint.begin(model);
    paint.state.mode = 'exploded';
    paint.snap(pitch, yaw, plan.selectorPitch);
    grab(0, 0, pitch === 0 && yaw === 0 ? xviewKey(model) : undefined);
  } else if (first.kind === 'shot' || first.kind === 'last') {
    await paint.begin(model);
    const state = paint.state;
    paint.snap(pitch, yaw, plan.selectorPitch);
    state.balances[state.index] = first.kind === 'last' ? 1 : state.capacity;
    paint.retracted()[state.index] = false;
    state.cylinderSteps = 0;
    (paint.scene as unknown as { fireEffects: { rngState: number } }).fireEffects.rngState = FIRE_RNG_SEED;
    if (!state.tap(T0)) throw new Error(`The state refused the shot for ${first.path}`);
    paint.scene.triggerShot(state.model);
    paint.draw(T0, 0, false);
    grab(0, 0, 'job/shot0');
    // Advance the effects in 20 ms steps from age 0; every ATLAS_SHOT_AGE_MS
    // age is a multiple of 20 ms, so each step lands exactly on a tick.
    const lastAge = t.shotAges[t.shotAges.length - 1];
    for (let ms = t.shotTickMs; ms <= lastAge; ms += t.shotTickMs) {
      paint.draw(T0 + ms, t.shotTickMs / 1000, false);
      const step = t.shotAges.indexOf(ms);
      if (step >= 0) grab(step, 0, step === 2 ? 'job/shot2' : undefined);
    }
    // Self-checks: the take must have actually animated against its base.
    const base = paint.snapshot(viewKey(model, pitch, yaw));
    const step0 = paint.snapshot('job/shot0');
    const step2 = paint.snapshot('job/shot2');
    if (base && step0) {
      assertDiffers(maxDiffRegion(step0, base, 0, 40, 170, 280),
        `${first.path} step 0 vs the view base near the muzzle`);
    }
    if (base && step2) {
      assertDiffers(maxDiffRegion(step2, base, 170, 40, 470, 280),
        `${first.path} step 2 vs the view base in the slide region`);
    }
  } else if (first.kind === 'swap') {
    await paint.begin(model);
    const state = paint.state;
    paint.snap(pitch, yaw, plan.selectorPitch);
    state.balances[state.index] = first.variant === 1 ? 0 : 2;
    paint.retracted()[state.index] = first.variant === 1;
    if (first.variant === 1) {
      // Settle the locked slide before the reload starts.
      for (let i = 1; i <= 10; i += 1) paint.draw(T0 + i * 100, 0.1, false);
    }
    const start = first.variant === 1 ? T0 + 1000 : T0;
    state.sync(start);
    state.refill(start);
    if (state.action?.kind !== 'swap') throw new Error(`Refill did not start a swap for ${first.path}`);
    paint.draw(start, 0, false);
    grab(0, first.variant, 'job/swap0');
    // Never sync after the refill: the swap action must persist through the take.
    for (let ms = 20; ms <= t.swapAges[t.swapAges.length - 1]; ms += 20) {
      paint.draw(start + ms, 0.02, false);
      const step = t.swapAges.indexOf(ms);
      if (step >= 0) grab(step, first.variant, step === 2 ? 'job/swap2' : undefined);
    }
    const step0 = paint.snapshot('job/swap0');
    const step2 = paint.snapshot('job/swap2');
    if (step0 && step2) {
      assertDiffers(maxDiffRegion(step2, step0, 0, 0, WIDTH, HEIGHT),
        `${first.path} step 2 vs step 0`);
    }
    // The locked-back slide must be present the moment the reload starts.
    if (first.variant === 1) {
      const base = paint.snapshot(viewKey(model, pitch, yaw));
      if (base && step0) {
        assertDiffers(maxDiffRegion(step0, base, 170, 40, 470, 280),
          `${first.path} step 0 vs the view base in the slide region`);
      }
    }
  } else if (first.kind === 'slots') {
    await paint.begin(model);
    const state = paint.state;
    paint.snap(pitch, yaw, plan.selectorPitch);
    state.balances[state.index] = 0;
    state.sync(T0);
    state.refill(T0);
    if (state.action?.kind !== 'slots') throw new Error(`Refill did not start a reload for ${first.path}`);
    paint.draw(T0, 0, false);
    for (let ms = 20; ms <= t.slotsPhases[t.slotsPhases.length - 1]; ms += 20) {
      const now = T0 + ms;
      state.sync(now);
      paint.draw(now, 0.02, false);
      const step = t.slotsPhases.indexOf(ms);
      if (step >= 0) grab(step, 0);
    }
  } else if (first.kind === 'slide') {
    await paint.begin(model);
    const state = paint.state;
    paint.snap(pitch, yaw, plan.selectorPitch);
    state.balances[state.index] = 0;
    paint.retracted()[state.index] = true;
    // One take per pose: each level settles fully inside the 0.8 s of draws.
    for (const { frame } of job.frames) {
      const drag = frame.step / t.slideLevels - 1;
      for (let i = 1; i <= 8; i += 1) paint.draw(T0 + i * 100, 0.1, false, drag, true);
      grab(frame.step, 0, frame.step === t.slideLevels ? 'job/slide3' : undefined);
    }
    // Self-check: a fully drawn slide must visibly differ from the base.
    const base = paint.snapshot(viewKey(model, pitch, yaw));
    const slide3 = paint.snapshot('job/slide3');
    if (base && slide3) {
      assertDiffers(maxDiffRegion(slide3, base, 170, 40, 470, 280),
        `${first.path} level 3 vs the view base in the slide region`);
    }
  } else if (first.kind === 'sway') {
    await paint.begin(model);
    const state = paint.state;
    paint.snap(pitch, yaw, plan.selectorPitch);
    state.balances[state.index] = state.capacity;
    paint.retracted()[state.index] = false;
    for (const { frame } of job.frames) {
      const drag = t.swayQ8[frame.step] / 256;
      for (let i = 1; i <= 8; i += 1) paint.draw(T0 + i * 100, 0.1, false, drag, false);
      grab(frame.step, 0);
    }
  } else if (first.kind === 'dial') {
    await paint.begin(model);
    const state = paint.state;
    paint.snap(pitch, yaw, plan.selectorPitch);
    // The cylinder turned to step / dialSubsteps of a chamber. A detent drag
    // makes the scene follow the finger (trackingDetent), so each draw lands on
    // the exact angle; the drum repeats every chamber.
    for (const { frame } of job.frames) {
      state.cylinderSteps = frame.step / t.dialSubsteps;
      paint.draw(T0 + 100, 0.1, false, 0, true);
      grab(frame.step, 0, `job/dial${frame.step}`);
    }
    // Self-check: every turned angle must visibly differ from the seated cylinder.
    const base = paint.snapshot(viewKey(model, pitch, yaw));
    for (const { frame } of job.frames) {
      const turned = paint.snapshot(`job/dial${frame.step}`);
      if (base && turned) {
        assertDiffers(maxDiffRegion(turned, base, 0, 0, WIDTH, HEIGHT),
          `${first.path} vs the view base`);
      }
    }
  } else if (first.kind === 'spread') {
    await paint.begin(model);
    paint.snap(pitch, yaw, plan.selectorPitch);
    paint.state.mode = 'exploded';
    // One clock through the increasing levels reproduces the web's
    // simultaneous spread (rate 10) and camera framing (rate 12) lerps:
    // level L is reached at t(L) = -ln(1 - L) / 10, each segment split into
    // 2 sub-steps (levels 1-2) or 4 (the last level).
    let now = T0;
    let previous = 0;
    for (const { frame } of job.frames) {
      const level = frame.step / (t.spreadLevels + 1);
      const target = -Math.log(1 - level) / SPREAD_RATE;
      const subSteps = frame.step <= 2 ? 2 : 4;
      const dt = (target - previous) / subSteps;
      for (let i = 0; i < subSteps; i += 1) {
        now += dt * 1000;
        paint.draw(now, dt, false);
      }
      previous = target;
      grab(frame.step, 0, frame.step === t.spreadLevels ? 'job/spread3' : undefined);
      if (frame.step === t.spreadLevels && pitch === 0 && yaw === 0) {
        const spread3 = paint.snapshot('job/spread3');
        const view = paint.snapshot(viewKey(model, 0, 0));
        const xview = paint.snapshot(xviewKey(model));
        if (spread3 && view) {
          assertDiffers(maxDiffRegion(spread3, view, 0, 0, WIDTH, HEIGHT),
            `${first.path} step 3 vs the view base`);
        }
        if (spread3 && xview) {
          assertDiffers(maxDiffRegion(spread3, xview, 0, 0, WIDTH, HEIGHT),
            `${first.path} step 3 vs the exploded view`);
        }
      }
    }
  } else {
    throw new Error(`Unknown frame kind ${first.kind}`);
  }
  paint.release();

  // Completeness: every unsaved frame of the job must have a capture before
  // anything is uploaded.
  for (const { index, frame } of job.frames) {
    if (saved.has(index)) continue;
    if (!grabs.has(`${frame.step}/${frame.variant}`)) {
      throw new Error(`Job ${job.key} produced no capture for step ${frame.step} `
        + `variant ${frame.variant} (${frame.path})`);
    }
  }
  const pending: { index: number; blob: Blob }[] = [];
  for (const { index, frame } of job.frames) {
    if (saved.has(index)) continue;
    const blob = grabs.get(`${frame.step}/${frame.variant}`);
    if (!blob) throw new Error(`Job ${job.key} produced no capture for ${frame.path}`);
    pending.push({ index, blob: await blob });
  }
  return pending;
}

async function request(url: string, init?: RequestInit) {
  const response = await fetch(url, init);
  const data = await response.json();
  if (!response.ok) throw new Error(data.error || `HTTP ${response.status}`);
  return data;
}

function completed(plan: Plan, result: Result) {
  progress.value = progress.max;
  status.textContent = `${plan.pilot ? 'Pilot pack' : 'Pack'}: wrote ${result.count} frames, `
    + `${result.bytes.toLocaleString()} bytes at JPEG quality ${result.quality}. ${result.output}`;
}

let paint: Painter;
async function exportAtlas() {
  button.disabled = true;
  const plan: Plan = await request('/api/plan');
  progress.max = plan.entries.length;
  progress.value = plan.saved.length;
  if (plan.result) return completed(plan, plan.result);
  if (plan.width !== WIDTH || plan.height !== HEIGHT || plan.models.join() !== catalog.map(model => model.id).join()) {
    throw new Error('The web catalog or stage size differs from the pack contract');
  }
  const saved = new Set(plan.saved);
  const jobs = buildJobs(plan).filter(job => job.frames.some(({ index }) => !saved.has(index)));
  const headers = { 'X-Atlas-Key': plan.key };
  let captures = 0;
  const display = (frame: Frame) => {
    if (frame.reference) return true;
    captures += 1;
    return captures % 8 === 0;
  };
  for (const job of jobs) {
    paint ??= createPainter();
    status.textContent = `${progress.value} / ${progress.max} captured · ${job.frames[0].frame.path}`
      + (job.frames.length > 1 ? ` (+${job.frames.length - 1} steps)` : '');
    for (const { index, blob } of await renderJob(paint, job, plan, display, saved)) {
      // Encoding and the acknowledged upload yield between frames, including in a background tab.
      await request(`/api/frames/${index}`, { method: 'POST', headers: { ...headers, 'Content-Type': 'image/png' }, body: blob });
      saved.add(index);
      progress.value = saved.size;
    }
  }
  status.textContent = `Packing ${progress.max} baseline JPEG frames…`;
  completed(plan, await request('/api/pack', { method: 'POST', headers }));
}

button.addEventListener('click', () => exportAtlas().catch(error => {
  console.error(error);
  status.textContent = `Export stopped. ${error.message || error}`;
  button.disabled = false;
}));
request('/api/plan').then((plan: Plan) => {
  progress.max = plan.entries.length;
  progress.value = plan.saved.length;
  if (plan.result) return completed(plan, plan.result);
  status.textContent = `${plan.saved.length} / ${plan.entries.length} captured`
    + `${plan.pilot ? ' · pilot plan' : ''}. Ready to export.`;
  button.disabled = false;
}).catch(error => { status.textContent = `Cannot load capture list. ${error.message}`; });
