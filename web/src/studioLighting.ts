import {
  Color, DirectionalLight, HemisphereLight, Mesh, MeshBasicMaterial, PlaneGeometry, PMREMGenerator,
  RectAreaLight, Scene, type WebGLRenderer, type WebGLRenderTarget,
} from 'three';
import { RectAreaLightUniformsLib } from 'three/addons/lights/RectAreaLightUniformsLib.js';

// The camera faces the origin from +Z. Card radiance is linear and may exceed 1.
const studio = {
  wallRadiance: 0.23,
  environmentIntensity: 0.85,
  cards: {
    overheadStrip: { position: [-1.4, 3.6, 2.4], width: 9, height: 1.8, tint: 0xfffaf3, radiance: 3.4 },
    backSweep: { position: [0, 2.8, -3.2], width: 7.5, height: 2.2, tint: 0xf1f6ff, radiance: 2.15 },
    frontBounce: { position: [1.8, -0.65, 4.8], width: 10, height: 4, tint: 0xf5f7fa, radiance: 0.72 },
    // The flag sits between the capture origin and the bounce to cut a dark band into its reflection.
    frontFlag: { position: [0.95, -0.58, 2.35], width: 6.5, height: 0.83, tint: 0xffffff, radiance: 0.06 },
    rearStrip: { position: [-3.2, 1.4, -2.5], width: 1.7, height: 6, tint: 0xe9f2ff, radiance: 2.8 },
  },
  key: { position: [0.55, 0.8, 2.1], width: 5.8, height: 0.55, tint: 0xfff8ef, intensity: 2.35 },
  rim: { position: [3.2, 1.9, -2.3], tint: 0xe4eff9, intensity: 1.8 },
} as const;

function bakeReflections(renderer: WebGLRenderer) {
  const room = new Scene();
  room.background = new Color().setScalar(studio.wallRadiance);
  const plane = new PlaneGeometry(1, 1);
  const cards = Object.values(studio.cards).map(({ position, width, height, tint, radiance }) => {
    const material = new MeshBasicMaterial({ color: new Color(tint).multiplyScalar(radiance), toneMapped: false });
    const card = new Mesh(plane, material);
    card.position.fromArray(position);
    card.scale.set(width, height, 1);
    card.lookAt(0, 0, 0);
    return card;
  });
  room.add(...cards);

  const pmrem = new PMREMGenerator(renderer);
  try {
    return pmrem.fromScene(room, 0.025, 0.1, 20, { size: 128 });
  } finally {
    pmrem.dispose();
    plane.dispose();
    for (const card of cards) card.material.dispose();
  }
}

export function installStudioLighting(renderer: WebGLRenderer, scene: Scene) {
  RectAreaLightUniformsLib.init();
  // A nearby strip varies across a flat face even with the orthographic camera.
  const key = new RectAreaLight(studio.key.tint, studio.key.intensity, studio.key.width, studio.key.height);
  key.position.fromArray(studio.key.position);
  key.lookAt(0, 0, 0);
  const rim = new DirectionalLight(studio.rim.tint, studio.rim.intensity);
  rim.position.fromArray(studio.rim.position);
  const bounce = new HemisphereLight(0xfbfbf7, 0xa4afb2, 0.95);
  scene.add(key, rim, bounce);
  scene.environmentIntensity = studio.environmentIntensity;

  let environment: WebGLRenderTarget | undefined;
  const updateEnvironment = () => {
    const previous = environment;
    environment = bakeReflections(renderer);
    scene.environment = environment.texture;
    previous?.dispose();
  };
  updateEnvironment();
  renderer.domElement.addEventListener('webglcontextrestored', updateEnvironment);

  return () => {
    renderer.domElement.removeEventListener('webglcontextrestored', updateEnvironment);
    scene.environment = null;
    environment?.dispose();
    scene.remove(key, rim, bounce);
    rim.dispose();
  };
}
