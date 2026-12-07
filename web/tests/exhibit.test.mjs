import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { test } from 'node:test';
import { Group, Mesh, Object3D, Quaternion } from 'three';
import { DetentDrag, ExhibitState, catalog, gestureAxis, timing } from '../src/state.ts';
import { ExhibitOrbit, deviceRotation } from '../src/orbit.ts';
import { createExhibitSelector, exhibitUrl } from '../src/models.ts';
import scenarios from '../../shared/scenarios.json' with { type:'json' };

for (const scenario of scenarios) {
  const targets = scenario.id.startsWith('W03') ? [0, 1, 2] : [scenario.model];
  for (const id of targets) test(`${scenario.id} / ${catalog[id].id}`, () => {
    const cues = [];
    const state = new ExhibitState(cue => cues.push(cue));
    state.index = id;
    state.balances[id] = scenario.balance;
    for (const [time, event, balance] of scenario.steps) {
      state[event](time);
      const expected = balance === 'full' ? catalog[id].capacity : balance;
      assert.equal(state.remaining,expected,`${event} at ${time}ms`);
    }
    assert.deepEqual(cues,scenario.cues);
  });
}

test('W01 cycles four models in both modes in catalog order',() => {
  const state = new ExhibitState();
  assert.equal(state.model.id,'glock-17');
  const order = ['desert-eagle','1911','revolver','glock-17'];
  for (const mode of ['interactive','exploded']) {
    state.mode = mode;
    for (const [i,expected] of order.entries()) {
      state.next(i);
      assert.equal(state.model.id,expected);
      assert.equal(state.mode,mode);
    }
  }
});

test('the model wheel previews independently, confirms once and leaves the next press to fire', () => {
  const cues = [];
  const state = new ExhibitState(cue => cues.push(cue));
  assert.equal(state.model.id, 'glock-17');
  state.openSelector(0);
  assert.equal(state.shownModel.id, 'glock-17');
  state.preview(1);
  assert.equal(state.shownModel.id, 'desert-eagle');
  assert.equal(state.model.id, 'glock-17');
  assert.equal(state.tap(10), false);
  state.refill(10);
  state.toggleMode(10);
  assert.equal(state.action, null);
  state.confirmSelection();
  assert.equal(state.selecting, false);
  assert.equal(state.mode, 'interactive');
  assert.equal(state.remaining, 7);
  assert.deepEqual(cues, ['switch', 'close']);
  assert.equal(state.tap(20), true);
  assert.equal(state.remaining, 6);
  assert.equal(cues.filter(cue => cue === 'pulse').length, 1);
  state.openSelector(30);
  state.preview(3);
  state.cancelSelection();
  assert.equal(state.shownModel.id, 'desert-eagle');
  assert.equal(state.remaining, 6);
  state.toggleMode(40);
  state.openSelector(45);
  state.preview(0);
  state.confirmSelection();
  assert.equal(state.mode, 'interactive');
  assert.equal(state.remaining, 17);
  state.openSelector(50);
  state.preview(2);
  state.togglePower(60);
  state.togglePower(70);
  assert.equal(state.selecting, false);
  assert.equal(state.model.id, 'glock-17');
});

test('unlimited fire works from empty and restores each finite balance and slide endpoint', () => {
  for (const [index, model] of catalog.entries()) {
    const state = new ExhibitState();
    state.index = index;
    for (let i = 0; i < model.capacity; i++) assert.ok(state.tap(i));
    const retracted = state.slideRetracted;
    state.setAmmoMode('unlimited', 100);
    assert.equal(state.emptySlide, false);
    const initialStep = state.cylinderSteps;
    for (let i = 0; i < 25; i++) assert.ok(state.tap(101 + i));
    assert.equal(state.remaining, 0);
    if (model.style === 'revolver') assert.equal(state.cylinderSteps, initialStep + 25);
    else assert.equal(state.swipe(-1), false);
    state.refill(150);
    assert.equal(state.action, null);
    state.next(200);
    const otherBalance = state.remaining;
    assert.ok(state.tap(201));
    assert.equal(state.remaining, otherBalance);
    state.next(205, index);
    state.setAmmoMode('reload', 210);
    assert.equal(state.remaining, 0);
    assert.equal(state.slideRetracted, retracted);
    assert.equal(state.emptySlide, model.style === 'magazine');
    assert.equal(state.tap(211), false);
  }
});

test('changing fire modes cancels a pending refill and retains completed revolver slots', () => {
  const state = new ExhibitState();
  state.tap(0);
  state.refill(10);
  state.setAmmoMode('unlimited', 30);
  state.sync(1500);
  assert.equal(state.remaining, 16);
  state.setAmmoMode('reload', 1510);
  state.next(1520, catalog.findIndex(model => model.style === 'revolver'));
  state.balances[state.index] = 1;
  state.refill(1530);
  state.setAmmoMode('unlimited', 1530 + timing.firstSlot);
  state.sync(4000);
  assert.equal(state.remaining, 2);
});

test('W02 gesture threshold and dominant direction at common boundaries',() => {
  for (let i=1; i<=20; i++) {
    assert.equal(gestureAxis(i/2,-2),null);
    assert.equal(gestureAxis(i+12,4),'horizontal');
    assert.equal(gestureAxis(-i,2*i+12),'vertical');
  }
});

test('W05 switching and elapsed-frame catch-up preserve per-model values and suppress stale cues',() => {
  const cues = [];
  const state = new ExhibitState(cue => cues.push(cue));
  state.index = 3;
  state.balances[3] = 2;
  state.refill(0);
  state.sync(595);
  state.sync(595);
  state.refill(610);
  state.next(690);
  assert.equal(state.remaining,catalog[0].capacity);
  state.sync(1710);
  state.next(1810,3);
  assert.equal(state.remaining,4);
  assert.deepEqual(cues,['transfer','slot','slot','switch','switch']);
  state.refill(1811);
  state.sync(3900);
  assert.equal(state.remaining,6);
  assert.deepEqual(cues.slice(-4),['transfer','slot','slot','settle']);
});

test('a detent completes once per stroke, including reversals without lifting', () => {
  const drag = new DetentDrag(100);
  assert.equal(drag.move(124), 0);
  assert.equal(drag.offset, .5);
  assert.equal(drag.move(148), 1);
  assert.equal(drag.offset, 0);
  assert.equal(drag.move(300), 0);
  assert.equal(drag.move(263), 0);
  assert.equal(drag.move(252), -1);
  assert.equal(drag.move(251), 0);
  assert.equal(drag.move(299), 1);
  assert.equal(drag.move(299), 0); // pointerup at the last pointermove

  const atRear = new DetentDrag(100, 1);
  assert.equal(atRear.move(190), 0);
  assert.equal(atRear.offset, 0);
  assert.equal(atRear.move(142), -1);
});

test('the cylinder indexes both ways across complete turns at full and empty balances', () => {
  const cues = [];
  const state = new ExhibitState(cue => cues.push(cue));
  state.index = catalog.findIndex(model => model.style === 'revolver');
  const capacity = state.capacity;
  for (const balance of [capacity, 0]) {
    state.balances[state.index] = balance;
    const before = state.cylinderSteps;
    cues.length = 0;
    for (const direction of [1, -1]) {
      for (let i = 0; i < 2 * capacity + 1; i++) {
        assert.equal(state.swipe(direction), true);
        assert.ok(state.cylinderIndex >= 0 && state.cylinderIndex < capacity);
      }
    }
    assert.equal(state.cylinderSteps, before);
    assert.equal(state.remaining, balance);
    assert.deepEqual(cues, Array(4 * capacity + 2).fill('dial'));
  }
  state.swipe(-1);
  assert.equal(state.cylinderIndex, capacity - 1);
  state.refill(0);
  assert.equal(state.swipe(1), false);
  state.sync(timing.firstSlot);
  state.interrupt(timing.firstSlot + 1);
  assert.equal(state.cylinderIndex, 0);
  assert.equal(state.tap(400), true);
  assert.equal(state.cylinderIndex, 1);
});

for (const [index, model] of catalog.entries()) {
  if (model.style !== 'magazine') continue;
  test(`${model.id} empty slide stays at each endpoint and cues only actual changes`, () => {
    const cues = [];
    const state = new ExhibitState(cue => cues.push(cue));
    state.index = index;
    assert.equal(state.swipe(1), false);
    for (let i = 0; i < model.capacity; i++) assert.equal(state.tap(i), true);
    assert.equal(state.slideRetracted, true);
    cues.length = 0;
    for (let i = 0; i < 12; i++) {
      assert.equal(state.swipe(1), false);
      assert.equal(state.swipe(-1), true);
      assert.equal(state.swipe(-1), false);
      assert.equal(state.slideRetracted, false);
      assert.equal(state.swipe(1), true);
      assert.equal(state.remaining, 0);
    }
    assert.deepEqual(cues, Array.from({length: 12}, () => ['return','slide']).flat());
    state.refill(100);
    assert.equal(state.swipe(-1), false);
    state.interrupt(200);
    state.next(210, (index + 1) % catalog.length);
    assert.equal(state.slideRetracted, false);
    state.next(220, index);
    assert.equal(state.slideRetracted, true);
    state.refill(230);
    state.sync(230 + timing.swap);
    assert.equal(state.slideRetracted, false);
    assert.equal(state.remaining, model.capacity);
  });
}

function assertRotation(a,b) { assert.ok(Math.abs(a.dot(b)) > .999999); }

test('W06 two full rotations and top/bottom views stay normalized',() => {
  const orbit = new ExhibitOrbit();
  const start = orbit.facing.clone();
  for (let i=1;i<=8;i++) {
    orbit.turn(90,0);
    assert.ok(Math.abs(orbit.facing.length()-1)<1e-8);
    if (i%4 === 0) assertRotation(orbit.facing,start);
    else assert.ok(Math.abs(start.dot(orbit.facing)) < .99);
  }
  orbit.turn(0,89);
  assert.notEqual(Math.abs(start.dot(orbit.facing)),1);
  orbit.turn(0,-179);
  assert.ok(Math.abs(orbit.facing.length()-1)<1e-8);
});

test('W07 regrip, drag takeover and recenter keep relative orientation continuous',() => {
  const orbit = new ExhibitOrbit();
  orbit.turn(180,0);
  const back = orbit.facing.clone();
  orbit.hold();
  orbit.turn(-166,0);
  assertRotation(orbit.facing,back);
  orbit.release();
  assertRotation(orbit.facing,back);
  orbit.turn(15,0);
  assert.ok(Math.abs(orbit.facing.dot(back))<.999);
  orbit.hold();
  orbit.drag(.37,.2);
  const dragged = orbit.facing.clone();
  orbit.release();
  assertRotation(orbit.facing,dragged);
  orbit.reset();
  assertRotation(orbit.facing,new Quaternion());
});

test('W08 adopting phone orientation and resuming starts from the existing view',() => {
  const orbit = new ExhibitOrbit();
  orbit.turn(125,17);
  const before = orbit.facing.clone();
  orbit.useSource(deviceRotation(19,71,-7,90));
  assertRotation(orbit.facing,before);
  orbit.hold();
  orbit.setDevice(deviceRotation(72,26,8,90));
  orbit.release();
  assertRotation(orbit.facing,before);
});

for (const model of catalog) test(`W09 ${model.id} uses a self-contained local GLB with its catalog groups`, async () => {
  const url = exhibitUrl(model.id);
  assert.equal(url.href, new URL(`../../assets/models/${model.id}.glb`, import.meta.url).href);
  const bytes = await readFile(url);
  assert.equal(bytes.toString('ascii',0,4),'glTF');
  assert.equal(bytes.readUInt32LE(4),2);
  assert.equal(bytes.readUInt32LE(8),bytes.length);
  assert.equal(bytes.toString('ascii',16,20),'JSON');
  const jsonEnd = 20 + bytes.readUInt32LE(12);
  const gltf = JSON.parse(bytes.toString('utf8',20,jsonEnd));
  assert.equal(gltf.asset.version,'2.0');

  for (const [index,buffer] of gltf.buffers.entries()) {
    if (buffer.uri !== undefined) {
      assert.match(buffer.uri,/^data:/i,'buffer must be embedded');
    } else {
      assert.equal(index,0);
      assert.equal(bytes.toString('ascii',jsonEnd+4,jsonEnd+8),'BIN\0');
      const chunkLength = bytes.readUInt32LE(jsonEnd);
      assert.ok(jsonEnd + 8 + chunkLength <= bytes.length);
      assert.ok(buffer.byteLength > 0 && chunkLength - buffer.byteLength >= 0 && chunkLength - buffer.byteLength <= 3);
    }
  }
  for (const view of gltf.bufferViews ?? []) {
    assert.ok(view.byteLength > 0 && (view.byteOffset ?? 0) + view.byteLength <= gltf.buffers[view.buffer].byteLength);
  }
  for (const image of gltf.images ?? []) {
    if (image.uri !== undefined) assert.match(image.uri,/^data:/i,'texture must be embedded');
    else assert.ok(gltf.bufferViews[image.bufferView],'texture must refer to a local buffer view');
  }
  for (const texture of gltf.textures ?? []) {
    if (texture.source !== undefined) assert.ok(gltf.images[texture.source]);
  }
  for (const material of gltf.materials ?? []) {
    const pbr = material.pbrMetallicRoughness;
    for (const map of [pbr?.baseColorTexture,pbr?.metallicRoughnessTexture,material.normalTexture,material.occlusionTexture,material.emissiveTexture]) {
      if (map) assert.ok(gltf.textures[map.index],'material must refer to a local texture');
    }
  }

  function primitivesBelow(index) {
    const node = gltf.nodes[index];
    const own = node.mesh === undefined ? [] : gltf.meshes[node.mesh].primitives;
    return own.concat((node.children ?? []).flatMap(primitivesBelow));
  }
  const roots = gltf.scenes[gltf.scene ?? 0].nodes;
  assert.deepEqual(roots.map(i => gltf.nodes[i].name).sort(), [...model.parts].sort());
  for (const index of roots) {
    const name = gltf.nodes[index].name;
    assert.equal(model.explode[name].length,3);
    const primitives = primitivesBelow(index);
    assert.ok(primitives.some(p => [4,5,6].includes(p.mode ?? 4)),`${name} must contain a triangle mesh`);
    for (const primitive of primitives) {
      const positions = gltf.accessors[primitive.attributes.POSITION];
      assert.equal(positions.type,'VEC3');
      assert.ok(positions.count > 0);
      if (primitive.material !== undefined) assert.ok(gltf.materials[primitive.material]);
    }
  }
});

function pendingModels() {
  const requests = [];
  const updates = [];
  const select = createExhibitSelector((model,result) => updates.push({ id:model.id, ...result }), {
    loadAsync(url) {
      const { promise, resolve, reject } = Promise.withResolvers();
      requests.push({ url, resolve, reject });
      return promise;
    },
  });
  return { select, requests, updates };
}

function nestedScene(model) {
  const scene = new Group();
  for (const [i,name] of model.parts.entries()) {
    const part = new Object3D();
    part.name = name;
    part.position.set(i + .25,-.5,.75);
    const inner = new Group();
    inner.add(new Mesh());
    part.add(inner);
    scene.add(part);
  }
  return { scene };
}

test('GLB selection shares pending requests, ignores out-of-order results and reuses loaded roots', async () => {
  const { select, requests, updates } = pendingModels();
  const [a,b] = catalog;
  const first = select(a);
  const second = select(b);
  assert.equal(select(a),first);
  assert.deepEqual(requests.map(r => r.url),[exhibitUrl(a.id).href,exhibitUrl(b.id).href]);
  const asset = nestedScene(a);
  asset.scene.children[0].userData.name = 'upper';
  asset.scene.children[2].name = `${a.parts[2]}_1`;
  asset.scene.children[2].userData.name = a.parts[2];
  requests[0].resolve(asset);
  await first;
  const ready = updates.at(-1);
  assert.equal(ready.status,'ready');
  assert.equal(ready.exhibit.root,asset.scene);
  assert.deepEqual(ready.exhibit.parts.map(p => p.node.uuid),asset.scene.children.map(node => node.uuid));
  const part = ready.exhibit.parts[0];
  part.node.position.x += 1;
  assert.deepEqual(part.home.toArray(),[.25,-.5,.75]);

  const other = nestedScene(b);
  requests[1].resolve(other);
  await second;
  assert.equal(updates.at(-1),ready);
  assert.deepEqual(updates.map(u => u.status),['loading','loading','loading','ready']);
  select(b);
  assert.equal(updates.at(-1).exhibit.root,other.scene);
  select(a);
  assert.equal(updates.at(-1).exhibit,ready.exhibit);
  assert.deepEqual(updates.slice(-2).map(u => u.status),['ready','ready']);
  assert.equal(requests.length,2);
});

test('GLB selection reports invalid current groups, ignores stale failures and allows retry', async () => {
  const { select, requests, updates } = pendingModels();
  const [a,b] = catalog;
  const stale = select(a);
  const current = select(b);
  const invalid = nestedScene(b);
  invalid.scene.children[0].clear();
  requests[1].resolve(invalid);
  await current;
  const failure = updates.at(-1);
  assert.equal(failure.id,b.id);
  assert.equal(failure.status,'error');
  assert.match(failure.error.message,/body/);
  const retry = select(b);
  assert.equal(requests[2].url,requests[1].url);
  const pending = updates.at(-1);
  assert.equal(pending.status,'loading');
  requests[0].reject(new Error('request failed'));
  await stale;
  assert.equal(updates.at(-1),pending);
  requests[2].resolve(nestedScene(b));
  await retry;
  assert.equal(updates.at(-1).id,b.id);
  assert.equal(updates.at(-1).status,'ready');
});

test('each firearm tracks its own independent shot count across reload, unlimited, dry fire, switching and sleep', () => {
  const state = new ExhibitState();
  assert.deepEqual(state.shots, [0, 0, 0, 0]);
  assert.equal(state.fired, 0);
  assert.equal(state.shownFired, 0);

  for (let i = 0; i < 3; i++) assert.equal(state.tap(i), true);
  assert.deepEqual(state.shots, [3, 0, 0, 0]);
  assert.equal(state.fired, 3);

  state.next(10, 1);
  assert.equal(state.model.id, 'desert-eagle');
  assert.equal(state.fired, 0);
  for (let i = 0; i < 7; i++) assert.equal(state.tap(20 + i), true);
  assert.equal(state.tap(30), false);
  assert.deepEqual(state.shots, [3, 7, 0, 0]);

  state.setAmmoMode('unlimited', 40);
  for (let i = 0; i < 5; i++) assert.equal(state.tap(50 + i), true);
  assert.deepEqual(state.shots, [3, 12, 0, 0]);

  state.setAmmoMode('reload', 60);
  state.next(70, 2);
  assert.equal(state.tap(71), true);
  assert.equal(state.tap(72), true);
  state.next(80, 3);
  for (let i = 0; i < 4; i++) assert.equal(state.tap(90 + i), true);
  assert.deepEqual(state.shots, [3, 12, 2, 4]);

  state.toggleMode(100);
  assert.equal(state.tap(101), false);
  state.toggleMode(110);
  state.refill(120);
  assert.equal(state.tap(125), false);
  state.sync(3000);
  state.togglePower(3010);
  assert.equal(state.tap(3020), false);
  state.togglePower(3030);
  state.openSelector(3040);
  state.preview(0);
  assert.equal(state.shownFired, 3);
  assert.equal(state.fired, 4);
  state.cancelSelection();
  assert.deepEqual(state.shots, [3, 12, 2, 4]);
});
