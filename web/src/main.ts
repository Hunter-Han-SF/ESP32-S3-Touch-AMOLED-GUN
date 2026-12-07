import { Euler, MathUtils, Quaternion } from 'three';
import { ExhibitAudio } from './audio.ts';
import { createExhibitSelector } from './models.ts';
import { ExhibitOrbit, deviceRotation } from './orbit.ts';
import { ExhibitScene, type ExhibitView } from './scene.ts';
import { DetentDrag, ExhibitState, catalog, gestureAxis } from './state.ts';
import { bindModelWheel } from './modelWheel.ts';
import creditsUrl from '../../assets/CREDITS.md?url&no-inline';
import './style.css';

const license = document.createElement('link');
license.rel = 'license';
license.href = creditsUrl;
document.head.append(license);

function byId<T extends HTMLElement = HTMLElement>(id: string) {
  return document.getElementById(id) as T;
}

const studio = byId('studio');
const viewToggle = byId<HTMLButtonElement>('view-toggle');
const viewPresets = byId('view-presets');
const sideView = byId<HTMLButtonElement>('view-side');
const obliqueView = byId<HTMLButtonElement>('view-oblique');
const screen = byId('screen');
const stage = byId('stage');
const modeLabel = byId('mode');
const shotCount = byId('shot-count');
const shotsFired = byId('shots-fired');
const count = byId('count');
const balance = byId('balance-label');
const slots = byId('slots');
const feedback = byId('feedback');
const boot = byId<HTMLButtonElement>('boot');
const pwr = byId<HTMLButtonElement>('pwr');
const key = byId<HTMLButtonElement>('key');
const selector = byId('model-selector');
const wheelElement = byId('picker-wheel');
const pickerBack = byId<HTMLButtonElement>('picker-back');
const explode = byId<HTMLButtonElement>('explode-toggle');
const ammoButtons = [...byId('ammo-modes').querySelectorAll<HTMLButtonElement>('[data-ammo-mode]')];
const mute = byId<HTMLButtonElement>('mute');
const reset = byId<HTMLButtonElement>('reset');
const motion = byId<HTMLButtonElement>('motion');
const tiltPad = byId('tilt-pad');
const hold = byId<HTMLButtonElement>('hold');
const steps = [...document.querySelectorAll<HTMLButtonElement>('[data-turn]')];
let holdForGrip = false;
const boardIcon = byId('board-icon');
const sourceLabel = byId('input-source');
const readout = byId('angles');
const instructions = byId('instructions');
const reduce = matchMedia('(prefers-reduced-motion: reduce)');
const audio = new ExhibitAudio();
const state = new ExhibitState(cue => { if (!state.asleep && !document.hidden) audio.play(cue,state.shownModel.id); });
const orbit = new ExhibitOrbit();
const simulatedPose = new Quaternion();
const cameraPose = new Quaternion();
const mobilePose = new Quaternion();
const readAngles = new Euler(0,0,0,'YXZ');
let scene: ExhibitScene | undefined;
let exhibitView: ExhibitView = 'device';
let statusText = '';
let statusUntil = 0;
let dragAmount = 0;
let pointer: {
  id:number; x:number; y:number; lastX:number; lastY:number;
  axis:ReturnType<typeof gestureAxis>; start:number; interactive:boolean; detent?:DetentDrag;
  slideCue?:DetentDrag; slideOpen?:boolean;
} | undefined;
let tilt: { id:number; x:number; y:number } | undefined;
let previous = performance.now();
let uiKey = '';
let slotKey = '';
let phoneRequested = false;
let phoneActive = false;
let phoneTimeout: number | undefined;
let phoneSample: [number,number,number] | undefined;
let displayAngle = 0;
let asleepHold = false;
const arrows = new Set<string>();
let frames = 0;
let framesSince = performance.now();

const modelShotLabels: HTMLSpanElement[] = [];
const modelButtons = catalog.map((model,index) => {
  const button = document.createElement('button');
  button.type = 'button';
  button.className = 'model-option';
  button.dataset.model = model.id;
  button.setAttribute('aria-label',model.name);
  const name = document.createElement('span');
  name.className = 'model-name';
  name.textContent = model.name;
  const stats = document.createElement('span');
  stats.className = 'model-stats';
  const capacity = document.createElement('span');
  capacity.className = 'model-capacity';
  capacity.id = `capacity-${model.id}`;
  capacity.textContent = `${model.capacity} 发`;
  const shotStat = document.createElement('span');
  shotStat.className = 'model-shots';
  shotStat.id = `shots-${model.id}`;
  shotStat.textContent = '射击 0 次';
  modelShotLabels.push(shotStat);
  stats.append(capacity,shotStat);
  button.setAttribute('aria-describedby',`${capacity.id} ${shotStat.id}`);
  button.append(name,stats);
  button.addEventListener('click',() => switchModel(index));
  byId('models').append(button);
  return button;
});

const wheel = bindModelWheel(wheelElement, byId('picker-count'), reduce, direction => {
  if (!state.selecting) return;
  switchModel((state.shownIndex + direction + catalog.length) % catalog.length);
});

const renderNotice = byId('render-error');
renderNotice.setAttribute('role','status');
const retryModel = document.createElement('button');
retryModel.type = 'button';
retryModel.textContent = '重新加载';
retryModel.addEventListener('pointerdown',event => event.stopPropagation());
retryModel.addEventListener('click',showSelectedModel);
let loadHintTimer: number | undefined;

const selectExhibit = createExhibitSelector((model,result) => {
  window.clearTimeout(loadHintTimer);
  renderNotice.hidden = true;
  stage.setAttribute('aria-busy',String(result.status === 'loading'));
  if (result.status === 'ready') {
    scene?.show(model,result.exhibit,!state.selecting && state.mode === 'exploded',exhibitView);
    // An embedded or background tab may not receive an animation frame after the download.
    if (!state.asleep) {
      drawExhibit(performance.now(),0,true);
      screen.dataset.geometryCount = String(scene?.geometryCount ?? 0);
    }
  } else if (result.status === 'loading') {
    scene?.hideModel();
    loadHintTimer = window.setTimeout(() => {
      renderNotice.textContent = `正在加载${model.name}的模型…`;
      renderNotice.hidden = false;
    },200);
  } else {
    renderNotice.replaceChildren(`${model.name}的模型加载失败。 `,retryModel);
    renderNotice.hidden = false;
    console.error(`加载 ${model.id}.glb 失败`,result.error);
  }
});

function showSelectedModel() {
  if (scene && !state.asleep) void selectExhibit(state.shownModel);
}

try {
  scene = new ExhibitScene(byId('world'));
  showSelectedModel();
} catch {
  renderNotice.textContent = '当前浏览器未能启用 WebGL 2。可继续试用余量和按键，三维预览需要支持 WebGL 2 的浏览器。';
  renderNotice.hidden = false;
}

function announce(text: string, duration = 750) {
  statusText = text;
  statusUntil = performance.now() + duration;
}

function paint(now: number) {
  const selecting = state.selecting;
  const expanded = !selecting && state.mode === 'exploded';
  const unlimited = state.ammoMode === 'unlimited';
  const action = state.action?.kind;
  const nextKey = [state.index,state.shownIndex,selecting,expanded,unlimited,state.remaining,state.shots.join(','),state.asleep,state.muted,action].join('/');
  if (uiKey !== nextKey) {
    uiKey = nextKey;
    screen.dataset.asleep = String(state.asleep);
    screen.dataset.selecting = String(selecting);
    screen.dataset.mode = state.mode;
    screen.dataset.model = state.shownModel.id;
    screen.dataset.ammoMode = state.ammoMode;
    screen.style.setProperty('--screen-accent',state.shownModel.accent);
    byId('model').textContent = state.shownModel.name;
    modeLabel.textContent = selecting ? '型号选择' : expanded ? '爆炸视图' : '互动模式';
    shotsFired.textContent = String(state.shownFired);
    shotCount.setAttribute('aria-label',`${state.shownModel.name}已射击 ${state.shownFired} 次`);
    selector.hidden = !selecting;
    if (selecting) wheel.update(state.shownIndex);
    balance.textContent = expanded ? '转动设备环视' : '余量';
    count.textContent = unlimited ? '∞' : `${state.remaining} / ${state.capacity}`;
    count.setAttribute('aria-label',unlimited ? '无限余量' : `余量 ${state.remaining} / ${state.capacity}`);
    count.hidden = expanded || selecting;
    slots.hidden = expanded || selecting || unlimited;
    byId('ammo-modes').hidden = expanded || selecting;
    for (const button of ammoButtons) {
      button.setAttribute('aria-pressed',String(button.dataset.ammoMode === state.ammoMode));
      button.disabled = state.asleep;
    }
    const circular = state.model.style === 'revolver';
    slots.classList.toggle('ring',circular);
    slots.classList.toggle('dense',state.capacity > 10);
    slots.classList.toggle('active',action === 'slots' || action === 'full');
    const nextSlots = `${state.capacity}/${state.remaining}`;
    if (slotKey !== nextSlots) {
      slotKey = nextSlots;
      slots.replaceChildren(...Array.from({ length:state.capacity },(_,i) => {
        const dot = document.createElement('i');
        dot.style.setProperty('--n',String(i));
        dot.classList.toggle('on',i < state.remaining);
        return dot;
      }));
    }
    mute.setAttribute('aria-pressed',String(state.muted));
    mute.setAttribute('aria-label',state.muted ? '取消静音' : '静音');
    mute.title = state.muted ? '取消静音' : '静音';
    byId('boot-label').textContent = selecting ? '下一把' : '选枪';
    byId('key-label').textContent = selecting ? '确认' : '开火';
    byId('power-label').textContent = state.asleep ? '唤醒' : '息屏';
    byId('explode-label').textContent = expanded ? '收拢' : '展开';
    explode.setAttribute('aria-pressed',String(expanded));
    explode.disabled = state.asleep || selecting;
    boot.setAttribute('aria-expanded',String(selecting));
    const horizontalHint = circular ? '横滑转动一格' : state.emptySlide ? '右滑拉开 · 左滑复位' : '横拖滑套';
    instructions.textContent = selecting ? '点滚轮或 BOOT 换下一把 · 上下滑动选枪 · KEY 确认'
      : expanded ? '拖动或转板环视 · 按住画面换握' : `点按或 KEY 开火 · ${horizontalHint}${unlimited ? '' : ' · 纵滑换弹'}`;
    boot.disabled = key.disabled = state.asleep;
    hold.disabled = state.asleep || !expanded;
    for (const step of steps) step.disabled = state.asleep || selecting;
    // The physical power key remains reachable when the screen is off.
    screen.inert = state.asleep;
    for (const [i,button] of modelButtons.entries()) {
      button.disabled = state.asleep;
      button.setAttribute('aria-pressed',String(i === state.shownIndex));
      modelShotLabels[i].textContent = `射击 ${state.shots[i]} 次`;
    }
  }
  const message = action === 'swap' ? '整组补充中' : action === 'slots' ? '逐格补充中' : action === 'full' ? '余量已满' : now < statusUntil ? statusText : '';
  if (feedback.textContent !== message) feedback.textContent = message;
}

function finishGesture() {
  dragAmount = 0;
  const previousPointer = pointer;
  pointer = undefined;
  if (!previousPointer) return;
  if (!previousPointer.interactive && !holdForGrip) orbit.release();
  if (stage.hasPointerCapture(previousPointer.id)) stage.releasePointerCapture(previousPointer.id);
}

function finishHold() {
  if (!holdForGrip) return;
  orbit.release();
  holdForGrip = false;
  hold.setAttribute('aria-pressed','false');
  byId('hold-label').textContent = '固定视角换握';
}

hold.addEventListener('click',() => {
  if (holdForGrip) { finishHold(); return; }
  if (state.asleep || state.mode !== 'exploded') return;
  finishGesture();
  holdForGrip = true;
  orbit.hold();
  hold.setAttribute('aria-pressed','true');
  byId('hold-label').textContent = '继续环视';
});

function triggerPulse(now: number) {
  if (!state.available) return;
  audio.unlock();
  if (state.tap(now)) {
    scene?.triggerShot(state.model);
    drawExhibit(now,0,reduce.matches);
  } else announce('余量为空');
  paint(now);
}

function endInteraction() {
  finishGesture();
  finishHold();
  tilt = undefined;
  arrows.clear();
  audio.stop();
  scene?.resetEffects();
  statusUntil = 0;
}

function presentModel() {
  orbit.reset();
  paint(performance.now());
  showSelectedModel();
}

function switchModel(index: number) {
  if (state.asleep || index === state.shownIndex) return;
  audio.unlock();
  endInteraction();
  if (state.selecting) state.preview(index);
  else state.next(performance.now(),index);
  presentModel();
}

function pressBoot() {
  if (state.asleep) return;
  if (state.selecting) { wheel.step(1); return; }
  audio.unlock();
  endInteraction();
  wheel.reset();
  state.openSelector(performance.now());
  presentModel();
  wheelElement.focus({preventScroll:true});
}

function closeSelector(confirm: boolean) {
  if (!state.selecting || state.asleep) return;
  endInteraction();
  wheel.reset();
  if (confirm) state.confirmSelection();
  else state.cancelSelection();
  presentModel();
  (confirm ? key : boot).focus({preventScroll:true});
}

function pressKey() {
  if (state.asleep) return;
  audio.unlock();
  if (state.selecting) { closeSelector(true); return; }
  if (state.mode === 'exploded') toggleMode();
  finishGesture();
  triggerPulse(performance.now());
}

function toggleMode() {
  if (state.asleep || state.selecting) return;
  audio.unlock();
  endInteraction();
  const now = performance.now();
  state.toggleMode(now);
  if (document.hidden) drawExhibit(now,0,true);
  paint(now);
}

function recenter() {
  if (state.asleep) return;
  finishGesture();
  finishHold();
  orbit.reset();
  announce('视角已回正');
}

function setExhibitView(view: ExhibitView) {
  finishGesture();
  arrows.clear();
  orbit.reset();
  exhibitView = view;
  scene?.setView(state.shownModel,view);

  const large = view !== 'device';
  studio.classList.toggle('large-view',large);
  viewPresets.hidden = !large;
  sideView.setAttribute('aria-pressed',String(view === 'side'));
  obliqueView.setAttribute('aria-pressed',String(view === 'oblique'));
  viewToggle.setAttribute('aria-expanded',String(large));
  byId('view-label').textContent = large ? '返回方屏' : '大图查看';
  if (large) viewToggle.setAttribute('aria-keyshortcuts','Escape');
  else {
    viewToggle.removeAttribute('aria-keyshortcuts');
    viewToggle.focus();
  }
  if (!state.asleep) drawExhibit(performance.now(),0,true);
}

viewToggle.addEventListener('click',() => setExhibitView(exhibitView === 'device' ? 'side' : 'device'));
sideView.addEventListener('click',() => setExhibitView('side'));
obliqueView.addEventListener('click',() => setExhibitView('oblique'));

function applyMobilePose() {
  if (!phoneSample) return;
  mobilePose.copy(deviceRotation(...phoneSample,displayAngle));
  if (state.asleep || document.hidden) return;
  if (phoneActive) orbit.setDevice(mobilePose);
}

function freezeForPause() {
  finishGesture();
  finishHold();
  wheel.reset();
  state.interrupt(performance.now());
  statusUntil = 0;
  audio.stop();
  scene?.resetEffects();
  arrows.clear();
  if (!asleepHold) { orbit.hold(); asleepHold = true; }
}

function resumeFromPause() {
  if (!asleepHold || state.asleep || document.hidden) return;
  if (phoneActive && phoneSample) orbit.setDevice(mobilePose);
  orbit.release();
  asleepHold = false;
  previous = performance.now();
}

function togglePower() {
  audio.unlock();
  if (!state.asleep) freezeForPause();
  state.togglePower(performance.now());
  if (state.asleep) scene?.clear();
  else { resumeFromPause(); showSelectedModel(); }
  paint(performance.now());
}

boot.addEventListener('click',pressBoot);
key.addEventListener('click',pressKey);
pickerBack.addEventListener('click',() => closeSelector(false));
explode.addEventListener('click',toggleMode);
for (const button of ammoButtons) button.addEventListener('click',() => {
  const mode = button.dataset.ammoMode;
  if ((mode !== 'unlimited' && mode !== 'reload') || mode === state.ammoMode || state.asleep || state.selecting) return;
  endInteraction();
  const now = performance.now();
  state.setAmmoMode(mode,now);
  paint(now);
  drawExhibit(now,0,true);
});
pwr.addEventListener('click',togglePower);
reset.addEventListener('click',recenter);
mute.addEventListener('click',() => {
  audio.unlock();
  state.muted = !state.muted;
  audio.muted = state.muted;
  if (state.muted) audio.stop();
  paint(performance.now());
});

function stagePoint(event: PointerEvent) {
  const box = stage.getBoundingClientRect();
  const scale = 480/box.width;
  return { x:(event.clientX-box.left)*scale, y:(event.clientY-box.top)*scale };
}

stage.addEventListener('pointerdown',event => {
  if (event.button !== 0 || state.asleep || state.selecting || pointer) return;
  const interactive = state.mode === 'interactive';
  if (interactive && !state.available) return;
  event.preventDefault();
  audio.unlock();
  stage.setPointerCapture(event.pointerId);
  const {x,y} = stagePoint(event);
  pointer = { id:event.pointerId,x,y,lastX:x,lastY:y,axis:null,start:performance.now(),interactive };
  if (!interactive) orbit.hold();
});

function moveStagePointer({x,y}: {x:number; y:number}) {
  if (!pointer) return;
  const dx = x-pointer.x;
  const dy = y-pointer.y;
  if (!pointer.axis) {
    pointer.axis = gestureAxis(dx,dy);
    if (!pointer.axis) return;
    if (pointer.interactive && pointer.axis === 'horizontal') {
      if (state.model.style === 'revolver') pointer.detent = new DetentDrag(pointer.x);
      else if (state.emptySlide) pointer.detent = new DetentDrag(pointer.x, state.slideRetracted ? 1 : -1);
      else {
        pointer.slideCue = new DetentDrag(x, dx >= 0 ? 1 : -1);
        pointer.slideOpen = true;
        audio.play('slide', state.model.id);
      }
    }
  }
  if (!pointer.interactive) orbit.drag((x-pointer.lastX)*.0105,(y-pointer.lastY)*.0105);
  else if (pointer.axis === 'horizontal') {
    if (pointer.detent) {
      const direction = pointer.detent.move(x);
      dragAmount = pointer.detent.offset;
      if (direction && state.swipe(direction)) {
        const text = state.model.style === 'revolver' ? `转轮 ${state.cylinderIndex + 1} / ${state.capacity}`
          : state.slideRetracted ? '滑套已拉开' : '滑套已复位';
        announce(text,550);
        const now = performance.now();
        paint(now);
        drawExhibit(now,0,reduce.matches);
      }
    } else {
      dragAmount = MathUtils.clamp(dx/105,-1,1);
      const stroke = pointer.slideCue?.move(x) ?? 0;
      if (stroke === 1) { pointer.slideOpen = true; audio.play('slide', state.model.id); }
      else if (stroke === -1) { pointer.slideOpen = false; audio.play('return', state.model.id); }
    }
  }
  pointer.lastX = x;
  pointer.lastY = y;
}

stage.addEventListener('pointermove',event => {
  if (pointer?.id === event.pointerId) moveStagePointer(stagePoint(event));
});

stage.addEventListener('pointerup',event => {
  if (pointer?.id !== event.pointerId) return;
  const now = performance.now();
  moveStagePointer(stagePoint(event));
  if (pointer.interactive && state.available) {
    if (pointer.axis === 'vertical') state.refill(now);
    else if (pointer.axis === 'horizontal') {
      if (!pointer.detent && (pointer.slideOpen || Math.abs(dragAmount) > 0.15)) audio.play('return',state.model.id);
    } else if (now-pointer.start < 600) triggerPulse(now);
  }
  finishGesture();
  paint(now);
});
for (const name of ['pointercancel','lostpointercapture']) stage.addEventListener(name,event => {
  if (pointer?.id === (event as PointerEvent).pointerId) finishGesture();
});

function simulate(yaw: number,pitch: number) {
  if (state.asleep || state.selecting || document.hidden) return;
  if (phoneActive || phoneRequested) stopPhone('模拟输入');
  orbit.turn(yaw,pitch);
  simulatedPose.setFromEuler(new Euler(MathUtils.degToRad(orbit.pitch),MathUtils.degToRad(orbit.yaw),0,'YXZ'));
}

for (const button of steps) button.addEventListener('click',() => {
  const [yaw,pitch] = button.dataset.turn!.split(',').map(Number);
  simulate(yaw,pitch);
});

tiltPad.addEventListener('pointerdown',event => {
  if (event.button !== 0 || state.asleep || state.selecting || tilt) return;
  tiltPad.setPointerCapture(event.pointerId);
  tilt = { id:event.pointerId,x:event.clientX,y:event.clientY };
});
tiltPad.addEventListener('pointermove',event => {
  if (tilt?.id !== event.pointerId) return;
  simulate((event.clientX-tilt.x)*1.65,(event.clientY-tilt.y)*1.65);
  tilt.x = event.clientX;
  tilt.y = event.clientY;
});
for (const name of ['pointerup','pointercancel','lostpointercapture']) tiltPad.addEventListener(name,event => {
  if (tilt?.id === (event as PointerEvent).pointerId) tilt = undefined;
});

window.addEventListener('keydown',event => {
  if (event.defaultPrevented || event.isComposing || event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.target instanceof Element && event.target.closest('input,textarea,select,[contenteditable],[role="textbox"]')) return;
  const focusedButton = event.target instanceof Element ? event.target.closest('button') : null;
  if (event.repeat && focusedButton && (event.key === 'Enter' || event.code === 'Space')) {
    event.preventDefault();
    return;
  }
  if (event.code === 'KeyB' || event.code === 'KeyK' || event.code === 'KeyP') {
    event.preventDefault();
    if (event.repeat) return;
    if (event.code === 'KeyB') pressBoot();
    else if (event.code === 'KeyK') pressKey();
    else togglePower();
    return;
  }
  if (state.selecting) {
    if (event.key === 'Escape') { event.preventDefault(); closeSelector(false); }
    else if (event.key === 'ArrowUp' || event.key === 'ArrowDown') {
      event.preventDefault();
      if (!event.repeat) wheel.step(event.key === 'ArrowDown' ? 1 : -1);
    } else if (!focusedButton && (event.key === 'Enter' || event.code === 'Space')) {
      event.preventDefault();
      if (!event.repeat) {
        if (event.key === 'Enter') pressKey();
        else wheel.step(1);
      }
    }
    return;
  }
  if (event.key === 'Escape') {
    if (exhibitView !== 'device' && !event.repeat && !event.shiftKey) {
      event.preventDefault();
      setExhibitView('device');
    }
    return;
  }
  if (event.key.startsWith('Arrow') && !state.asleep) { event.preventDefault(); arrows.add(event.key); return; }
  if (event.repeat) return;
  if (event.code === 'KeyR') { finishGesture(); audio.unlock(); state.refill(performance.now()); }
  if (event.code === 'Space' && !focusedButton) { event.preventDefault(); pressKey(); }
});
window.addEventListener('keyup',event => { arrows.delete(event.key); });
window.addEventListener('blur',() => { arrows.clear(); finishGesture(); wheel.reset(); });

document.addEventListener('visibilitychange',() => {
  if (document.hidden) freezeForPause();
  else resumeFromPause();
});

function orientationChanged() {
  displayAngle = window.screen.orientation?.angle ?? window.orientation ?? 0;
  if (!phoneSample) return;
  mobilePose.copy(deviceRotation(...phoneSample,displayAngle));
  if (phoneActive && !state.asleep && !document.hidden) orbit.useSource(mobilePose);
}

function onOrientation(event: DeviceOrientationEvent) {
  if (event.alpha == null || event.beta == null || event.gamma == null) return;
  phoneSample = [event.alpha,event.beta,event.gamma];
  applyMobilePose();
  if (!phoneActive) {
    phoneActive = true;
    orbit.useSource(mobilePose);
    window.clearTimeout(phoneTimeout);
    sourceLabel.textContent = '手机体感';
    byId('motion-label').textContent = '关闭体感';
    motion.setAttribute('aria-pressed','true');
  }
}

function stopPhone(label: string) {
  window.clearTimeout(phoneTimeout);
  window.removeEventListener('deviceorientation',onOrientation);
  phoneRequested = phoneActive = false;
  phoneSample = undefined;
  orbit.useSource(simulatedPose);
  motion.disabled = false;
  byId('motion-label').textContent = '开启体感';
  motion.setAttribute('aria-pressed','false');
  sourceLabel.textContent = label;
}

motion.addEventListener('click',async () => {
  if (phoneRequested) { stopPhone('模拟输入'); return; }
  if (!window.isSecureContext) { sourceLabel.textContent = '需 HTTPS · 模拟输入'; return; }
  const api = window.DeviceOrientationEvent as (typeof DeviceOrientationEvent & { requestPermission?: () => Promise<string> }) | undefined;
  if (!api) { sourceLabel.textContent = '体感不可用 · 模拟输入'; return; }
  motion.disabled = true;
  if (api.requestPermission) {
    try {
      if (await api.requestPermission() !== 'granted') { stopPhone('体感权限未开启 · 模拟输入'); return; }
    } catch { stopPhone('体感权限未开启 · 模拟输入'); return; }
  }
  phoneRequested = true;
  motion.disabled = false;
  byId('motion-label').textContent = '取消等待';
  sourceLabel.textContent = '等待传感器 · 模拟输入';
  orientationChanged();
  window.addEventListener('deviceorientation',onOrientation);
  phoneTimeout = window.setTimeout(() => { if (!phoneActive) stopPhone('未收到体感数据 · 模拟输入'); },2400);
});
window.screen.orientation?.addEventListener('change',orientationChanged);
window.addEventListener('orientationchange',orientationChanged);

function drawExhibit(now: number, dt: number, immediate: boolean) {
  if (state.selecting) cameraPose.identity();
  else orbit.perspective(state.mode === 'exploded',cameraPose);
  scene?.draw(state,cameraPose,dragAmount,pointer?.detent !== undefined,now,dt,immediate);
}

function animate(now: number) {
  requestAnimationFrame(animate);
  const dt = Math.min(.06,(now-previous)/1000);
  previous = now;
  if (document.hidden || state.asleep) return;
  state.sync(now);
  if (arrows.size) {
    simulate((Number(arrows.has('ArrowRight'))-Number(arrows.has('ArrowLeft')))*dt*150,
      (Number(arrows.has('ArrowDown'))-Number(arrows.has('ArrowUp')))*dt*150);
  }
  drawExhibit(now,dt,reduce.matches);
  readAngles.setFromQuaternion(cameraPose,'YXZ');
  const degrees = `${Math.round(MathUtils.radToDeg(readAngles.y))}° / ${Math.round(MathUtils.radToDeg(readAngles.x))}°`;
  if (readout.textContent !== degrees) readout.textContent = degrees;
  const boardPose = `rotateX(${phoneActive ? MathUtils.radToDeg(readAngles.x) : orbit.pitch}deg) rotateY(${phoneActive ? MathUtils.radToDeg(readAngles.y) : orbit.yaw}deg)`;
  if (boardIcon.style.transform !== boardPose) boardIcon.style.transform = boardPose;
  paint(now);
  frames++;
  if (now-framesSince >= 1000) {
    screen.dataset.fps = (frames*1000/(now-framesSince)).toFixed(1);
    screen.dataset.geometryCount = String(scene?.geometryCount ?? 0);
    frames = 0;
    framesSince = now;
  }
}

// Direct review links open the same controls, state and renderer as an interactive visit.
const requestedView = new URLSearchParams(window.location.search).get('view');
if (requestedView === 'selector') state.openSelector(performance.now());
if (requestedView === 'side' || requestedView === 'oblique' || requestedView === 'exploded') {
  if (requestedView === 'exploded') state.toggleMode(performance.now());
  setExhibitView(requestedView === 'side' ? 'side' : 'oblique');
}
paint(performance.now());
requestAnimationFrame(animate);
