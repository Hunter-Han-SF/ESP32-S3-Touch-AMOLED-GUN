import catalogSource from '../../shared/catalog.json' with { type: 'json' };

export type Model = (typeof catalogSource)[number];
export const catalog = catalogSource;
export const timing = { swap: 780, firstSlot: 350, slot: 245, settle: 300, full: 430 } as const;
export type Mode = 'interactive' | 'exploded';
export type AmmoMode = 'reload' | 'unlimited';
export type Cue = 'transfer' | 'dock' | 'slot' | 'settle' | 'full' | 'pulse' | 'empty' | 'slide' | 'return' | 'dial' | 'spread' | 'close' | 'switch';
export type Action = { kind: 'swap' | 'slots' | 'full'; start: number; initial: number };

export function gestureAxis(dx: number, dy: number) {
  if (Math.hypot(dx, dy) < 12) return null;
  return Math.abs(dx) >= Math.abs(dy) ? 'horizontal' : 'vertical';
}

export type SwipeDirection = -1 | 1;

// One stop per stroke. After a stop, measure the return stroke from the furthest point reached.
export class DetentDrag {
  private anchor: number;
  private latched: -1 | 0 | 1;
  offset = 0;

  constructor(startX: number, latched: -1 | 0 | 1 = 0) {
    this.anchor = startX;
    this.latched = latched;
  }

  move(x: number): SwipeDirection | 0 {
    if (this.latched === 1) this.anchor = Math.max(this.anchor, x);
    if (this.latched === -1) this.anchor = Math.min(this.anchor, x);
    this.offset = (x - this.anchor) / 48;
    if (Math.abs(this.offset) < 1) return 0;
    this.latched = this.offset > 0 ? 1 : -1;
    this.anchor = x;
    this.offset = 0;
    return this.latched;
  }
}

export class ExhibitState {
  index = 0;
  mode: Mode = 'interactive';
  ammoMode: AmmoMode = 'reload';
  private candidate: number | null = null;
  asleep = false;
  muted = false;
  action: Action | null = null;
  readonly balances = catalog.map(model => model.capacity);
  readonly shots = catalog.map(() => 0);
  private readonly retractedSlides = catalog.map(() => false);
  cylinderSteps = 0;
  private lastTime = 0;

  private readonly sound: (cue: Cue) => void;

  constructor(sound: (cue: Cue) => void = () => {}) { this.sound = sound; }

  get model() { return catalog[this.index]; }
  get selecting() { return this.candidate !== null; }
  get shownIndex() { return this.candidate ?? this.index; }
  get shownModel() { return catalog[this.shownIndex]; }
  get remaining() { return this.balances[this.index]; }
  get capacity() { return this.model.capacity; }
  get fired() { return this.shots[this.index]; }
  get shownFired() { return this.shots[this.shownIndex]; }
  get slideRetracted() { return this.retractedSlides[this.index]; }
  get emptySlide() {
    return !this.selecting && this.ammoMode === 'reload' && this.model.style === 'magazine' && this.remaining === 0;
  }
  get cylinderIndex() { return ((this.cylinderSteps % this.capacity) + this.capacity) % this.capacity; }
  get available() { return !this.asleep && !this.selecting && this.mode === 'interactive' && !this.action; }

  sync(now: number, playCues = true) {
    if (!Number.isFinite(now)) return;
    this.lastTime = Math.max(this.lastTime, now);
    if (!this.action) return;
    const elapsed = this.lastTime - this.action.start;
    if (this.action.kind === 'full') {
      if (elapsed >= timing.full) this.action = null;
      return;
    }
    if (this.action.kind === 'swap') {
      if (elapsed >= timing.swap) {
        this.balances[this.index] = this.capacity;
        this.retractedSlides[this.index] = false;
        this.action = null;
        if (playCues) this.sound('dock');
      }
      return;
    }
    const { initial } = this.action;
    const steps = 1 + Math.floor((elapsed - timing.firstSlot) / timing.slot);
    const target = Math.min(this.capacity, initial + Math.max(0, steps));
    while (this.remaining < target) {
      this.balances[this.index]++;
      this.cylinderSteps++;
      if (playCues) this.sound('slot');
    }
    if (elapsed >= timing.firstSlot + (this.capacity - initial - 1) * timing.slot + timing.settle) {
      this.action = null;
      if (playCues) this.sound('settle');
    }
  }

  tap(now: number) {
    this.sync(now);
    if (!this.available) return false;
    if (this.ammoMode === 'reload') {
      if (this.remaining === 0) { this.sound('empty'); return false; }
      this.balances[this.index]--;
      if (this.emptySlide) this.retractedSlides[this.index] = true;
    }
    if (this.model.style === 'revolver') this.cylinderSteps++;
    this.shots[this.index]++;
    this.sound('pulse');
    return true;
  }

  swipe(direction: SwipeDirection) {
    if (!this.available) return false;
    if (this.model.style === 'revolver') {
      this.cylinderSteps += direction;
      this.sound('dial');
      return true;
    }
    const retract = direction === 1;
    if (!this.emptySlide || this.slideRetracted === retract) return false;
    this.retractedSlides[this.index] = retract;
    this.sound(retract ? 'slide' : 'return');
    return true;
  }

  refill(now: number) {
    this.sync(now);
    if (!this.available || this.ammoMode === 'unlimited') return;
    const kind = this.remaining === this.capacity ? 'full' : this.model.style === 'revolver' ? 'slots' : 'swap';
    this.action = { kind, start: this.lastTime, initial: this.remaining };
    this.sound(kind === 'full' ? 'full' : 'transfer');
  }

  interrupt(now: number) {
    this.sync(now, false);
    this.action = null;
  }

  setAmmoMode(mode: AmmoMode, now: number) {
    if (this.asleep || this.selecting || mode === this.ammoMode) return;
    this.interrupt(now);
    this.ammoMode = mode;
  }

  openSelector(now: number) {
    if (this.asleep || this.selecting) return;
    this.interrupt(now);
    this.candidate = this.index;
  }

  preview(index: number) {
    if (this.asleep || !this.selecting || !catalog[index] || this.candidate === index) return;
    this.candidate = index;
    this.sound('switch');
  }

  confirmSelection() {
    if (this.asleep || this.candidate === null) return;
    this.index = this.candidate;
    this.candidate = null;
    this.mode = 'interactive';
    this.sound('close');
  }

  cancelSelection() { this.candidate = null; }

  next(now: number, index = (this.index + 1) % catalog.length) {
    if (this.asleep || this.selecting || index === this.index || !catalog[index]) return;
    this.interrupt(now);
    this.index = index;
    this.sound('switch');
  }

  toggleMode(now: number) {
    if (this.asleep || this.selecting) return;
    this.interrupt(now);
    this.mode = this.mode === 'interactive' ? 'exploded' : 'interactive';
    this.sound(this.mode === 'exploded' ? 'spread' : 'close');
  }

  togglePower(now: number) {
    this.interrupt(now);
    this.cancelSelection();
    this.asleep = !this.asleep;
  }
}
