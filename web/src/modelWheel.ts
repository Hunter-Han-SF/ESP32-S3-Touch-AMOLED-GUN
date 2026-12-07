import { catalog, type SwipeDirection } from './state.ts';

export function bindModelWheel(element: HTMLElement, counter: HTMLElement, reduced: MediaQueryList, selectStep: (direction: SwipeDirection) => void) {
  const track = element.querySelector<HTMLElement>('#picker-track')!;
  const previous = element.querySelector<HTMLElement>('#picker-prev')!;
  const current = element.querySelector<HTMLElement>('#picker-current')!;
  const next = element.querySelector<HTMLElement>('#picker-next')!;
  let pointer: { id: number; x: number; y: number; axis: 'horizontal' | 'vertical' | null } | undefined;
  let offset = 0;
  let eatClick = false;
  let animation: Animation | undefined;
  let wheelDistance = 0;
  let lastWheel = -Infinity;
  let lastStep = -Infinity;
  let wheelSign = 0;

  function pitch() {
    return Math.max(24, next.offsetTop - current.offsetTop, current.offsetHeight);
  }

  function translate(px: number) {
    offset = px;
    track.style.setProperty('--wheel-offset', `${px}px`);
  }

  function settle(from: number) {
    animation?.cancel();
    translate(0);
    if (!reduced.matches && Math.abs(from) > 1) {
      animation = track.animate([{transform: `translateY(${from}px)`}, {transform: 'translateY(0)'}],
        {duration: 170, easing: 'cubic-bezier(.18,.78,.24,1)'});
    }
  }

  function step(direction: SwipeDirection) {
    selectStep(direction);
    settle(offset + direction * pitch());
  }

  function update(index: number) {
    const count = catalog.length;
    previous.textContent = catalog[(index + count - 1) % count].name;
    current.textContent = catalog[index].name;
    next.textContent = catalog[(index + 1) % count].name;
    current.setAttribute('aria-posinset', String(index + 1));
    current.setAttribute('aria-setsize', String(count));
    counter.textContent = `${String(index + 1).padStart(2, '0')} / ${String(count).padStart(2, '0')}`;
  }

  function reset() {
    if (pointer && element.hasPointerCapture(pointer.id)) element.releasePointerCapture(pointer.id);
    pointer = undefined;
    animation?.cancel();
    translate(0);
    eatClick = false;
    wheelDistance = 0;
    lastStep = lastWheel = -Infinity;
  }

  element.addEventListener('pointerdown', event => {
    if (pointer || event.button !== 0 || !event.isPrimary) return;
    animation?.cancel();
    translate(0);
    eatClick = false;
    pointer = { id: event.pointerId, x: event.clientX, y: event.clientY, axis: null };
    element.setPointerCapture(event.pointerId);
    element.focus({preventScroll: true});
  });

  function trackPointer(event: PointerEvent) {
    if (!pointer || pointer.id !== event.pointerId) return;
    const dx = event.clientX - pointer.x, dy = event.clientY - pointer.y;
    if (!pointer.axis && Math.hypot(dx,dy) >= 7) {
      pointer.axis = Math.abs(dy) >= Math.abs(dx) ? 'vertical' : 'horizontal';
    }
    if (pointer.axis === 'vertical') translate(Math.max(-pitch(),Math.min(pitch(),dy)));
  }
  element.addEventListener('pointermove', trackPointer);
  element.addEventListener('pointerup', event => {
    if (!pointer || pointer.id !== event.pointerId) return;
    trackPointer(event);
    eatClick = pointer.axis !== null;
    if (pointer.axis === 'vertical' && Math.abs(offset) >= Math.max(12,pitch() * .32)) {
      step(offset < 0 ? 1 : -1);
    } else settle(offset);
    pointer = undefined;
  });
  function cancelPointer(event: PointerEvent) {
    if (pointer?.id !== event.pointerId) return;
    pointer = undefined;
    eatClick = true;
    settle(offset);
  }
  element.addEventListener('pointercancel', cancelPointer);
  element.addEventListener('lostpointercapture', cancelPointer);
  element.addEventListener('click', () => {
    if (!eatClick) step(1);
    eatClick = false;
  });
  element.addEventListener('wheel', event => {
    if (event.ctrlKey || Math.abs(event.deltaX) > Math.abs(event.deltaY) || !event.deltaY) return;
    event.preventDefault();
    const now = performance.now(), sign = Math.sign(event.deltaY);
    if (now - lastWheel > 160 || wheelSign !== sign) {
      wheelDistance = 0;
      lastStep = -Infinity;
    }
    lastWheel = now;
    wheelSign = sign;
    if (now - lastStep < 145) return;
    const unit = event.deltaMode === 1 ? 16 : event.deltaMode === 2 ? element.clientHeight : 1;
    wheelDistance += event.deltaY * unit;
    if (Math.abs(wheelDistance) < 18) return;
    step(wheelDistance > 0 ? 1 : -1);
    lastStep = now;
    wheelDistance = 0;
  }, {passive: false});

  return { update, step, reset };
}
