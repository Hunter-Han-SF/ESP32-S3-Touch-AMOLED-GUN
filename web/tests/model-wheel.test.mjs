import assert from 'node:assert/strict';
import { test } from 'node:test';
import { bindModelWheel } from '../src/modelWheel.ts';
import { ExhibitState, catalog } from '../src/state.ts';

test('wheel tap, vertical drag and scroll each advance one preview without confirming', () => {
  const state = new ExhibitState();
  state.openSelector(0);
  const rows = new Map(['prev','current','next'].map((key,i) => [
    `#picker-${key}`, { offsetHeight: 42, offsetTop: 42*i, setAttribute() {} },
  ]));
  rows.set('#picker-track', { style: { setProperty() {} } });
  const surface = Object.assign(new EventTarget(), {
    querySelector: key => rows.get(key), focus() {}, setPointerCapture() {},
    hasPointerCapture: () => false, clientHeight: 126,
  });
  const counter = {};
  const wheel = bindModelWheel(surface, counter, { matches: true }, direction => {
    state.preview((state.shownIndex + direction + catalog.length) % catalog.length);
    wheel.update(state.shownIndex);
  });
  function send(type, props = {}) {
    const event = Object.assign(new Event(type, {cancelable: true}), {
      button: 0, isPrimary: true, pointerId: 1, clientX: 50, clientY: 50, ...props,
    });
    surface.dispatchEvent(event);
  }

  wheel.update(0);
  assert.equal(rows.get('#picker-current').textContent, 'Glock 17');
  assert.equal(rows.get('#picker-prev').textContent, '左轮');
  send('pointerdown'); send('pointerup'); send('click');
  assert.equal(state.shownModel.id, 'desert-eagle');
  assert.equal(counter.textContent, '02 / 04');
  send('pointerdown'); send('pointermove', {clientY: -30}); send('pointerup', {clientY: -33}); send('click');
  assert.equal(state.shownModel.id, '1911');
  send('pointerdown'); send('pointerup', {clientY: 98}); send('click');
  assert.equal(state.shownModel.id, 'desert-eagle');
  send('pointerdown'); send('pointermove', {clientY: -20}); send('pointercancel'); send('click');
  assert.equal(state.shownModel.id, 'desert-eagle');
  send('wheel', {deltaY: -85, deltaX: 0, deltaMode: 0});
  send('wheel', {deltaY: -60, deltaX: 0, deltaMode: 0});
  assert.equal(state.shownModel.id, 'glock-17');
  wheel.step(-1);
  assert.equal(state.shownModel.id, 'revolver');
  wheel.step(1);
  assert.equal(state.shownModel.id, 'glock-17');
  assert.equal(state.selecting, true);
  assert.equal(state.remaining, 17);
});
