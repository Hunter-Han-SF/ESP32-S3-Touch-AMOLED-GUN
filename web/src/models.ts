import type { Group } from 'three';
import { GLTFLoader } from 'three/addons/loaders/GLTFLoader.js';
import type { Model } from './state.ts';

export function exhibitUrl(id: string) {
  return new URL(`../../assets/models/${id}.glb`, import.meta.url);
}

function bindExhibit(model: Model, root: Group) {
  if (root.children.length !== model.parts.length) {
    throw new Error(`${model.id}.glb 应包含 ${model.parts.length} 个顶层外观组`);
  }
  const nodes = new Map(root.children.map(node => {
    // GLTFLoader keeps the authored name in userData when it uniquifies a node name.
    const name = model.parts.includes(node.name) ? node.name : node.userData.name;
    return [name, node] as const;
  }));
  const parts = model.parts.map(name => {
    const node = nodes.get(name);
    if (!node?.getObjectByProperty('isMesh', true)) {
      throw new Error(`${model.id}.glb 缺少外观组 ${name} 或组内网格`);
    }
    return { name, node, home: node.position.clone(), orientation: node.quaternion.clone() };
  });
  const node = root.getObjectByName('trigger_pivot');
  const trigger = node && { node, home: node.position.clone(), orientation: node.quaternion.clone() };
  return { root, parts, trigger };
}

export type Exhibit = ReturnType<typeof bindExhibit>;
type ExhibitLoad = { status: 'loading' } | { status: 'ready'; exhibit: Exhibit } | { status: 'error'; error: unknown };

export function createExhibitSelector(
  update: (model: Model, result: ExhibitLoad) => void,
  loader: Pick<GLTFLoader, 'loadAsync'> = new GLTFLoader(),
) {
  const loaded = new Map<string, Exhibit>();
  const pending = new Map<string, Promise<void>>();
  let selectedId: string;

  return (model: Model) => {
    const { id } = model;
    selectedId = id;
    const cached = loaded.get(id);
    if (cached) {
      update(model, { status: 'ready', exhibit: cached });
      return;
    }

    update(model, { status: 'loading' });
    const inFlight = pending.get(id);
    if (inFlight) return inFlight;

    const request = loader.loadAsync(exhibitUrl(id).href)
      .then(({ scene }) => bindExhibit(model, scene))
      .then(exhibit => {
        pending.delete(id);
        loaded.set(id, exhibit);
        if (selectedId === id) update(model, { status: 'ready', exhibit });
      }, error => {
        pending.delete(id);
        if (selectedId === id) update(model, { status: 'error', error });
      });
    pending.set(id, request);
    return request;
  };
}
