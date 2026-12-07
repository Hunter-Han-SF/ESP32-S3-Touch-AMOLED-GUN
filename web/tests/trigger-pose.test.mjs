import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { test } from 'node:test';
import { Object3D, Vector3 } from 'three';
import { exhibitUrl } from '../src/models.ts';
import { poseTrigger } from '../src/scene.ts';
import { catalog } from '../src/state.ts';

for (const { id } of catalog) test(`${id} trigger pulls on the first frame, holds and returns to its GLB pose`, async () => {
  const bytes = await readFile(exhibitUrl(id));
  const gltf = JSON.parse(bytes.toString('utf8', 20, 20 + bytes.readUInt32LE(12)));
  const body = gltf.nodes.find(node => node.name === 'body');
  const pivot = body.children.map(i => gltf.nodes[i]).find(node => node.name === 'trigger_pivot');
  assert.ok(pivot);
  const node = new Object3D();
  node.position.fromArray(pivot.translation);
  if (pivot.rotation) node.quaternion.fromArray(pivot.rotation);
  const trigger = { node, home: node.position.clone(), orientation: node.quaternion.clone() };
  const primitives = gltf.meshes[pivot.mesh].primitives;
  const lowerEdge = Math.min(...primitives.map(p => gltf.accessors[p.attributes.POSITION].min[1]));
  const marker = new Vector3(0, lowerEdge, 0);
  const restX = node.localToWorld(marker.clone()).x;
  const sample = age => {
    poseTrigger(trigger, id, age);
    return node.localToWorld(marker.clone()).x - restX;
  };

  const peak = sample(0);
  assert.ok(peak > .10, 'the lower edge must move visibly rearward');
  assert.equal(node.quaternion.equals(trigger.orientation), id === '1911');
  assert.equal(node.position.equals(trigger.home), id !== '1911');
  for (const age of [16, 50, 80]) assert.equal(sample(age), peak);
  let previous = peak;
  for (const age of [90, 120, 145, 180, 205]) {
    const pull = sample(age);
    assert.ok(pull > 0 && pull < previous);
    previous = pull;
  }
  for (let i = 0; i < 20; i++) {
    assert.equal(sample(0), peak);
    sample(150);
  }
  for (const age of [210, 900, Infinity, -1]) {
    assert.equal(sample(age), 0);
    assert.ok(node.position.equals(trigger.home) && node.quaternion.equals(trigger.orientation));
  }
});
