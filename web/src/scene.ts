import { Box3, Euler, Group, MathUtils, NeutralToneMapping, OrthographicCamera, Quaternion, Scene, Vector3, WebGLRenderer } from 'three';
import { FireEffects, getModelBallistics } from './fireEffects.ts';
import { installStudioLighting } from './studioLighting.ts';
import type { Exhibit } from './models.ts';
import type { ExhibitState, Model } from './state.ts';
import { timing } from './state.ts';

const galleryAngles = {
  side: new Euler(0, 0, 0),
  oblique: new Euler(.23, .58, 0, 'YXZ'),
};
export type ExhibitView = 'device' | keyof typeof galleryAngles;

const zero = new Vector3();
const approach = (dt: number, speed: number) => 1 - Math.exp(-dt * speed);
const triggerSwing: Readonly<Record<string, number>> = { 'glock-17': .53, 'desert-eagle': .43, revolver: .38 };

// The first painted frame is the peak. Each sample starts from the authored GLB pose.
export function poseTrigger(trigger: NonNullable<Exhibit['trigger']>, modelId: string, ageMs = Infinity) {
  const { node, home, orientation } = trigger;
  node.position.copy(home);
  node.quaternion.copy(orientation);
  const pull = ageMs >= 0 ? 1 - MathUtils.smoothstep(ageMs, 80, 210) : 0;
  if (pull === 0) return;
  if (modelId === '1911') node.position.x += .14 * pull;
  else node.rotateZ((triggerSwing[modelId] ?? 0) * pull);
}

export class ExhibitScene {
  private readonly renderer: WebGLRenderer;
  private readonly scene = new Scene();
  private readonly camera = new OrthographicCamera(-3, 3, 2, -2, .1, 80);
  private readonly rig = new Group();
  private readonly recoilGroup = new Group();
  private readonly gunGroup = new Group();
  private readonly fxGroup = new Group();
  private readonly fireEffects = new FireEffects();
  private readonly view = new Quaternion();
  private readonly target = new Quaternion();
  private readonly baseView = new Quaternion();
  private readonly bounds = new Box3();
  private readonly boxSize = new Vector3();
  private readonly boxCenter = new Vector3();
  private active?: Exhibit;
  private exploded = 0;
  private sway = 0;
  private slideLock = 0;
  private cylinderPose = 0;
  private paintedCylinder = 0;
  private shotAt = -Infinity;
  private pendingShot?: string;
  private aspect = 1.64;
  private frameHalfHeight = 1.75;
  private presented = false;
  private hasVisibleModel = false;
  private readonly paintedView = new Quaternion();
  private paintedSpread = 0;
  private paintedSway = 0;
  private paintedLock = 0;
  private paintedEffect = false;
  private paintedSelecting = false;
  private framingSettled = false;
  private readonly fitCanvas: () => void;

  constructor(host: HTMLElement) {
    // Idle exhibits skip GPU frames. Keep the last image when a WebView replaces its compositor surface.
    this.renderer = new WebGLRenderer({ alpha: true, antialias: true, preserveDrawingBuffer: true, powerPreference: 'high-performance' });
    this.renderer.setPixelRatio(Math.min(window.devicePixelRatio, 1.65));
    this.renderer.setClearColor(0, 0);
    this.renderer.toneMapping = NeutralToneMapping;
    host.replaceChildren(this.renderer.domElement);
    const releaseLighting = installStudioLighting(this.renderer, this.scene);
    this.fxGroup.add(this.fireEffects.muzzleGroup);
    this.recoilGroup.add(this.gunGroup, this.fxGroup);
    this.rig.add(this.recoilGroup, this.fireEffects.worldGroup);
    this.scene.add(this.rig);
    this.camera.position.set(0, 0, 12);
    let width = 0;
    let height = 0;
    let resizeFrame = 0;
    this.fitCanvas = () => {
      const w = host.clientWidth, h = host.clientHeight;
      if (!w || !h || (w === width && h === height)) return;
      width = w;
      height = h;
      this.aspect = w / h;
      this.renderer.setSize(w, h, false);
      if (this.hasVisibleModel) {
        this.frameGroup(1);
        this.renderer.render(this.scene, this.camera);
      }
      // A background WebView can resize with animation paused and its pose cache invalidated.
      cancelAnimationFrame(resizeFrame);
      resizeFrame = requestAnimationFrame(() => {
        if (this.hasVisibleModel) this.renderer.render(this.scene, this.camera);
      });
    };
    this.fitCanvas();
    const observer = new ResizeObserver(this.fitCanvas);
    observer.observe(host);
    const invalidate = () => { this.presented = false; };
    const onContextLost = (event: Event) => {
      event.preventDefault();
      console.error('WebGL context lost');
    };
    this.renderer.domElement.addEventListener('webglcontextlost', onContextLost);
    this.renderer.domElement.addEventListener('webglcontextrestored', invalidate);
    const onPageHide = (event: PageTransitionEvent) => {
      if (event.persisted) return;
      window.removeEventListener('pagehide', onPageHide);
      observer.disconnect();
      cancelAnimationFrame(resizeFrame);
      this.renderer.domElement.removeEventListener('webglcontextlost', onContextLost);
      this.renderer.domElement.removeEventListener('webglcontextrestored', invalidate);
      this.fireEffects.dispose();
      releaseLighting();
    };
    window.addEventListener('pagehide', onPageHide);
  }

  get geometryCount() { return this.renderer.info.memory.geometries; }

  hideModel() {
    this.active = undefined;
    this.gunGroup.clear();
    this.fireEffects.reset();
    this.clear();
  }

  resetEffects() {
    this.shotAt = -Infinity;
    this.pendingShot = undefined;
    this.slideLock = 0;
    this.recoilGroup.position.set(0, 0, 0);
    this.recoilGroup.rotation.set(0, 0, 0);
    this.fireEffects.reset();
    this.presented = false;
  }

  triggerShot(model: Model) {
    if (!this.active) return;
    this.pendingShot = model.id;
    this.presented = false;
  }

  setView(model: Model, view: ExhibitView) {
    const angles = view === 'device' ? new Euler(model.view[1], -model.view[0], .10, 'YXZ') : galleryAngles[view];
    this.baseView.setFromEuler(angles);
    this.view.copy(this.baseView);
    this.rig.quaternion.copy(this.view);
    this.presented = false;
  }

  show(model: Model, exhibit: Exhibit, exploded: boolean, view: ExhibitView = 'device') {
    this.gunGroup.clear();
    this.active = exhibit;
    this.gunGroup.add(exhibit.root);
    this.resetEffects();
    this.exploded = exploded ? 1 : 0;
    this.setView(model, view);
    this.sway = 0;
  }

  draw(
    state: ExhibitState,
    cameraPose: Quaternion,
    drag: number,
    trackingDetent: boolean,
    now: number,
    dt: number,
    reduced: boolean,
  ) {
    const active = this.active;
    if (!active) return;
    if (!this.presented) this.fitCanvas();
    const { shownModel: model, selecting } = state;
    const expanded = !selecting && state.mode === 'exploded';
    const interactive = !selecting && !expanded;
    const action = interactive ? state.action : null;
    const revolver = model.style === 'revolver';
    const emptySlide = interactive && state.emptySlide;
    const animate = interactive && !reduced;
    // On either side of the picker, present the new pose even on a zero-dt draw.
    const snapPose = selecting || this.paintedSelecting || reduced;
    const k = snapPose ? 1 : approach(dt, 10);
    this.exploded = MathUtils.lerp(this.exploded, expanded ? 1 : 0, k);
    const freeDrag = animate && !emptySlide && !revolver ? drag : 0;
    this.sway = MathUtils.lerp(this.sway, freeDrag, k);
    if (selecting) this.view.copy(this.baseView);
    else {
      this.target.copy(cameraPose).invert().multiply(this.baseView);
      this.view.slerp(this.target, k);
    }

    if (!animate) {
      if (this.shotAt !== -Infinity) this.fireEffects.reset();
      this.shotAt = -Infinity;
    } else if (this.pendingShot === model.id) {
      this.shotAt = now;
      this.fireEffects.trigger(model.id);
    }
    this.pendingShot = undefined;

    // An input redraw can have a slightly later timestamp than the following animation frame.
    const effectNow = Math.max(now, this.shotAt);
    const shotAge = effectNow - this.shotAt;
    const ballistics = getModelBallistics(model.id);
    const shotActive = shotAge < 260;
    const preview = animate ? drag : 0;
    const followFinger = snapPose || trackingDetent;
    const targetLock = emptySlide ? 0.88 * MathUtils.clamp(Number(state.slideRetracted) + preview, 0, 1) : 0;
    const lockStep = followFinger ? 1 : approach(dt, targetLock > this.slideLock ? 24 : 26);
    this.slideLock = MathUtils.lerp(this.slideLock, targetLock, lockStep);
    if (Math.abs(this.slideLock - targetLock) < 0.001) this.slideLock = targetLock;
    const lockSettling = this.slideLock !== targetLock;
    const targetCylinder = interactive && revolver ? state.cylinderSteps + preview : 0;
    this.cylinderPose = MathUtils.lerp(this.cylinderPose, targetCylinder, followFinger ? 1 : approach(dt, 38));
    if (Math.abs(this.cylinderPose - targetCylinder) < 0.001) this.cylinderPose = targetCylinder;

    const fxActive = animate && this.fireEffects.update(effectNow, dt);
    const hasEffect = interactive && (action !== null || fxActive || shotActive || lockSettling);

    // The enlarged studio is expensive; a settled exhibit needs no new GPU frame.
    if (this.presented && this.framingSettled && !hasEffect && !this.paintedEffect
      && selecting === this.paintedSelecting
      && 1 - Math.abs(this.view.dot(this.paintedView)) < 1e-10
      && Math.abs(this.exploded - this.paintedSpread) < .00001
      && Math.abs(this.sway - this.paintedSway) < .00001
      && Math.abs(this.slideLock - this.paintedLock) < .00001
      && this.cylinderPose === this.paintedCylinder) return;

    this.paintedView.copy(this.view);
    this.paintedSpread = this.exploded;
    this.paintedSway = this.sway;
    this.paintedLock = this.slideLock;
    this.paintedCylinder = this.cylinderPose;
    this.paintedEffect = hasEffect;
    this.paintedSelecting = selecting;

    this.rig.quaternion.copy(this.view);
    this.rig.position.set(0, 0, 0);
    this.recoilGroup.position.set(0, 0, 0);
    this.recoilGroup.rotation.set(0, 0, 0);

    // 1. Place parts in rest/exploded pose first so bounds & framing remain rock-solid during recoil/blowback.
    const transform: Record<string, number[] | undefined> = model.explode;
    for (const { name, node: child, home, orientation } of active.parts) {
      const offset = transform[name];
      if (!offset) continue;
      child.position.copy(home);
      const full = this.exploded;
      child.position.x += offset[0] * full;
      child.position.y += offset[1] * full;
      child.position.z += offset[2] * full;
      child.quaternion.copy(orientation);
    }

    const trigger = active.trigger;
    if (trigger) poseTrigger(trigger, model.id);
    // Box3 updates descendants, so refresh the rig and recoil parents in their rest pose first.
    this.gunGroup.updateWorldMatrix(true, false);
    this.bounds.setFromObject(this.gunGroup);
    this.bounds.getCenter(this.boxCenter);
    this.bounds.getSize(this.boxSize);
    this.rig.position.sub(this.boxCenter);

    // 2. Apply interactive mechanical animations & recoil kick.
    const age = action ? now - action.start : 0;
    let slideBlowback = 0;
    let recoilAmount = 0;
    if (shotActive) {
      if (trigger) poseTrigger(trigger, model.id, shotAge);
      if (shotAge < 44) {
        slideBlowback = Math.sin((shotAge / 44) * Math.PI * 0.5);
      } else if (shotAge < 175) {
        slideBlowback = Math.pow(Math.max(0, 1 - (shotAge - 44) / 131), 1.5);
      }
      if (shotAge < 42) {
        recoilAmount = Math.sin((shotAge / 42) * Math.PI * 0.5);
      } else {
        recoilAmount = Math.pow(Math.max(0, 1 - (shotAge - 42) / 218), 2.0);
      }
    }

    const totalSlideBack = Math.max(slideBlowback, this.slideLock);
    if (animate) {
      if (model.style === 'revolver') {
        this.recoilGroup.position.set(recoilAmount * 0.115, recoilAmount * 0.044, 0);
        this.recoilGroup.rotation.z = -recoilAmount * 0.095;
      } else {
        this.recoilGroup.position.set(recoilAmount * 0.095, recoilAmount * 0.032, 0);
        this.recoilGroup.rotation.z = -recoilAmount * 0.068;
      }
    }

    let revSwing = 0;
    if (animate && action?.kind === 'slots') {
      const totalMs = timing.firstSlot + Math.max(0, model.capacity - action.initial - 1) * timing.slot + timing.settle;
      const open = Math.min(1, age / 200);
      const close = Math.min(1, Math.max(0, (totalMs - age) / 220));
      revSwing = Math.sin(Math.min(open, close) * Math.PI * 0.5);
    }

    for (const { name, node: child } of active.parts) {
      if (!interactive) continue;
      if (name === 'upper' && !revolver) {
        child.position.x += .47 * this.sway + ballistics.slideTravel * totalSlideBack;
      }
      if (name === 'barrel' && ballistics.barrelTilt > 0) {
        const slideFactor = MathUtils.clamp(totalSlideBack + Math.max(0, this.sway) * 0.75, 0, 1.1);
        child.position.x += 0.03 * slideFactor;
        child.position.y -= 0.098 * slideFactor;
        child.rotateZ(-0.036 * slideFactor);
      }
      if (name === 'dial') child.rotateX((this.cylinderPose % model.capacity) * 2 * Math.PI / model.capacity);
      if (!reduced) {
        if (name === 'hammer') {
          let hammerAngle = 0;
          if (model.style === 'revolver') {
            if (shotAge >= 0 && shotAge < 115) {
              if (shotAge < 24) hammerAngle = -0.46 * (shotAge / 24);
              else if (shotAge < 52) hammerAngle = -0.46 + 0.64 * ((shotAge - 24) / 28);
              else hammerAngle = 0.18 * (1 - (shotAge - 52) / 63);
            }
          } else if (shotAge >= 0 && shotAge < 62) {
            const strike = shotAge < 18 ? shotAge / 18 : Math.max(0, 1 - (shotAge - 18) / 44);
            hammerAngle = 0.62 * strike;
          } else if (totalSlideBack > 0.05) {
            hammerAngle = -0.08 * totalSlideBack;
          }
          child.rotateZ(hammerAngle);
        }
        if ((name === 'dial' || name === 'crane') && revSwing > 0) {
          child.position.z += 0.54 * revSwing;
          child.position.y -= 0.10 * revSwing;
        }
        if (name === 'insert' && action?.kind === 'swap') {
          const u = MathUtils.clamp(age / timing.swap, 0, 1);
          if (ballistics.reloadVector) {
            let pull = 0;
            if (u < 0.35) pull = Math.sin((u / 0.35) * Math.PI * 0.5);
            else if (u < 0.62) pull = 1;
            else pull = Math.cos(((u - 0.62) / 0.38) * Math.PI * 0.5);
            child.position.x += ballistics.reloadVector[0] * pull * 0.95;
            child.position.y += ballistics.reloadVector[1] * pull * 0.95;
            child.position.z += ballistics.reloadVector[2] * pull * 0.95;
          } else {
            const arc = Math.sin(Math.PI * u);
            child.position.y -= arc * .52;
            child.position.z += arc * .22;
          }
        }
      }
    }

    this.frameGroup(snapPose ? 1 : approach(dt, 12));
    this.renderer.render(this.scene, this.camera);
    this.presented = true;
    this.hasVisibleModel = true;
  }

  private frameGroup(blend: number) {
    const half = Math.max(1.36, this.boxSize.y * .60, this.boxSize.x * .64 / this.aspect);
    if (!Number.isFinite(half)) return;
    if (!Number.isFinite(this.frameHalfHeight)) this.frameHalfHeight = half;
    this.frameHalfHeight = MathUtils.lerp(this.frameHalfHeight, half, blend);
    this.framingSettled = Math.abs(half - this.frameHalfHeight) < .0001;
    // Keep all groups inside the viewport while the apparent framing settles.
    const viewHeight = Math.max(half * .94, this.frameHalfHeight);
    this.camera.top = viewHeight;
    this.camera.bottom = -viewHeight;
    this.camera.left = -viewHeight * this.aspect;
    this.camera.right = viewHeight * this.aspect;
    this.camera.updateProjectionMatrix();
  }

  clear() {
    this.presented = false;
    this.hasVisibleModel = false;
    this.renderer.clear();
    this.rig.position.copy(zero);
  }
}
