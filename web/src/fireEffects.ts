import {
  CanvasTexture,
  DoubleSide,
  Group,
  LatheGeometry,
  MathUtils,
  Mesh,
  MeshBasicMaterial,
  MeshStandardMaterial,
  NormalBlending,
  PlaneGeometry,
  PointLight,
  Sprite,
  SpriteMaterial,
  SRGBColorSpace,
  Vector2,
  Vector3,
} from 'three';

export interface ModelBallistics {
  muzzle: readonly [number, number, number];
  ejectionPort: readonly [number, number, number];
  slideTravel: number;
  barrelTilt: number;
  reloadVector: readonly [number, number, number] | null;
  ejectsShell: boolean;
  flashScale: number;
  shellScale?: number;
}

const BALLISTICS: Record<string, ModelBallistics> = {
  'glock-17': {
    muzzle: [-2.24, 0.313, 0],
    ejectionPort: [-0.26, 0.44, -0.20],
    slideTravel: 0.62,
    barrelTilt: 0.045,
    reloadVector: [0.38, -0.94, 0],
    ejectsShell: true,
    flashScale: 1.0,
  },
  'desert-eagle': {
    muzzle: [-2.61, 0.332, 0],
    ejectionPort: [0.15, 0.42, -0.26],
    slideTravel: 0.74,
    barrelTilt: 0.0,
    reloadVector: [0.25, -0.97, 0],
    ejectsShell: true,
    flashScale: 1.32,
    shellScale: 1.18,
  },
  '1911': {
    muzzle: [-2.19, 0.301, 0],
    ejectionPort: [-0.18, 0.42, -0.20],
    slideTravel: 0.62,
    barrelTilt: 0.036,
    reloadVector: [0.31, -0.95, 0],
    ejectsShell: true,
    flashScale: 1.08,
    shellScale: 1.08,
  },
  revolver: {
    muzzle: [-2.52, 0.39, 0],
    ejectionPort: [0, 0.39, -0.22],
    slideTravel: 0,
    barrelTilt: 0,
    reloadVector: null,
    ejectsShell: false,
    flashScale: 1.24,
  },
};

export function getModelBallistics(modelId: string): ModelBallistics {
  return BALLISTICS[modelId] ?? BALLISTICS['glock-17'];
}

function createPlumeTexture() {
  const canvas = document.createElement('canvas');
  canvas.width = 256;
  canvas.height = 128;
  const ctx = canvas.getContext('2d')!;
  ctx.clearRect(0, 0, 256, 128);

  // Longitudinal flame cone extending from right edge (u=1, muzzle base) toward left (u=0, tip)
  const grad = ctx.createLinearGradient(256, 64, 16, 64);
  grad.addColorStop(0.0, 'rgba(255, 255, 240, 1.0)');
  grad.addColorStop(0.22, 'rgba(255, 224, 120, 0.95)');
  grad.addColorStop(0.55, 'rgba(255, 138, 36, 0.65)');
  grad.addColorStop(0.88, 'rgba(255, 76, 12, 0.16)');
  grad.addColorStop(1.0, 'rgba(255, 50, 0, 0.0)');

  ctx.fillStyle = grad;
  ctx.beginPath();
  ctx.moveTo(256, 48);
  ctx.quadraticCurveTo(160, 18, 22, 56);
  ctx.quadraticCurveTo(8, 64, 22, 72);
  ctx.quadraticCurveTo(160, 110, 256, 80);
  ctx.closePath();
  ctx.fill();

  // Bright inner spear
  const core = ctx.createLinearGradient(256, 64, 96, 64);
  core.addColorStop(0.0, 'rgba(255, 255, 255, 1.0)');
  core.addColorStop(0.45, 'rgba(255, 244, 186, 0.85)');
  core.addColorStop(1.0, 'rgba(255, 190, 80, 0.0)');
  ctx.fillStyle = core;
  ctx.beginPath();
  ctx.moveTo(256, 56);
  ctx.quadraticCurveTo(180, 44, 92, 64);
  ctx.quadraticCurveTo(180, 84, 256, 72);
  ctx.closePath();
  ctx.fill();

  // Secondary lateral exhaust gas wings near muzzle collar
  const wing = ctx.createRadialGradient(232, 64, 2, 232, 64, 58);
  wing.addColorStop(0.0, 'rgba(255, 235, 165, 0.85)');
  wing.addColorStop(0.45, 'rgba(255, 145, 40, 0.40)');
  wing.addColorStop(1.0, 'rgba(255, 90, 10, 0.0)');
  ctx.fillStyle = wing;
  ctx.fillRect(172, 4, 84, 120);

  const tex = new CanvasTexture(canvas);
  tex.colorSpace = SRGBColorSpace;
  return tex;
}

function createStarTexture() {
  const canvas = document.createElement('canvas');
  canvas.width = 256;
  canvas.height = 256;
  const ctx = canvas.getContext('2d')!;
  ctx.clearRect(0, 0, 256, 256);

  ctx.save();
  ctx.translate(128, 128);
  const rays = 6;
  for (let i = 0; i < rays; i++) {
    ctx.save();
    ctx.rotate((Math.PI * 2 * i) / rays);
    const g = ctx.createLinearGradient(0, 0, 124, 0);
    g.addColorStop(0.0, 'rgba(255, 255, 242, 0.95)');
    g.addColorStop(0.28, 'rgba(255, 200, 96, 0.72)');
    g.addColorStop(0.7, 'rgba(255, 110, 22, 0.22)');
    g.addColorStop(1.0, 'rgba(255, 60, 0, 0.0)');
    ctx.fillStyle = g;
    ctx.beginPath();
    ctx.moveTo(0, -14);
    ctx.quadraticCurveTo(64, -8, 122, 0);
    ctx.quadraticCurveTo(64, 8, 0, 14);
    ctx.closePath();
    ctx.fill();
    ctx.restore();
  }
  const glow = ctx.createRadialGradient(0, 0, 2, 0, 0, 62);
  glow.addColorStop(0, 'rgba(255, 255, 255, 1)');
  glow.addColorStop(0.35, 'rgba(255, 230, 150, 0.85)');
  glow.addColorStop(1, 'rgba(255, 140, 30, 0)');
  ctx.fillStyle = glow;
  ctx.beginPath();
  ctx.arc(0, 0, 62, 0, Math.PI * 2);
  ctx.fill();
  ctx.restore();

  const tex = new CanvasTexture(canvas);
  tex.colorSpace = SRGBColorSpace;
  return tex;
}

function createCoreTexture() {
  const canvas = document.createElement('canvas');
  canvas.width = 128;
  canvas.height = 128;
  const ctx = canvas.getContext('2d')!;
  const grad = ctx.createRadialGradient(64, 64, 2, 64, 64, 62);
  grad.addColorStop(0.0, 'rgba(255, 255, 255, 1.0)');
  grad.addColorStop(0.28, 'rgba(255, 242, 185, 0.92)');
  grad.addColorStop(0.62, 'rgba(255, 160, 50, 0.35)');
  grad.addColorStop(1.0, 'rgba(255, 100, 15, 0.0)');
  ctx.fillStyle = grad;
  ctx.fillRect(0, 0, 128, 128);
  const tex = new CanvasTexture(canvas);
  tex.colorSpace = SRGBColorSpace;
  return tex;
}

function createSmokeTexture() {
  const canvas = document.createElement('canvas');
  canvas.width = 128;
  canvas.height = 128;
  const ctx = canvas.getContext('2d')!;
  ctx.clearRect(0, 0, 128, 128);
  for (let i = 0; i < 4; i++) {
    const ox = 64 + (i - 1.5) * 9;
    const oy = 64 + ((i % 2) - 0.5) * 10;
    const g = ctx.createRadialGradient(ox, oy, 4, ox, oy, 46);
    g.addColorStop(0.0, 'rgba(220, 224, 230, 0.38)');
    g.addColorStop(0.55, 'rgba(185, 190, 198, 0.16)');
    g.addColorStop(1.0, 'rgba(155, 160, 168, 0.0)');
    ctx.fillStyle = g;
    ctx.fillRect(0, 0, 128, 128);
  }
  const tex = new CanvasTexture(canvas);
  tex.colorSpace = SRGBColorSpace;
  return tex;
}

function createBrassShellGeometry() {
  // 9x19mm spent casing profile (~0.41 units long, ~0.215 units diameter -> scaled nicely for 480x480 readability)
  const pts = [
    new Vector2(0.001, -0.205),
    new Vector2(0.108, -0.205),
    new Vector2(0.108, -0.184),
    new Vector2(0.090, -0.178),
    new Vector2(0.090, -0.155),
    new Vector2(0.108, -0.148),
    new Vector2(0.104, 0.205),
    new Vector2(0.088, 0.205),
    new Vector2(0.088, 0.06),
    new Vector2(0.001, 0.06),
  ];
  return new LatheGeometry(pts, 14);
}

interface ShellState {
  mesh: Mesh;
  active: boolean;
  age: number;
  lifetime: number;
  baseScale: number;
  vel: Vector3;
  angVel: Vector3;
}

interface SmokeState {
  sprite: Sprite;
  material: SpriteMaterial;
  active: boolean;
  age: number;
  lifetime: number;
  startScale: number;
  endScale: number;
  baseOpacity: number;
  vel: Vector3;
}

interface PendingEjection {
  delayMs: number;
  triggeredAt: number | null;
  ballistics: ModelBallistics;
}

const FLASH_DURATION_MS = 115;

export class FireEffects {
  readonly muzzleGroup = new Group();
  readonly worldGroup = new Group();

  private readonly plumeTex: CanvasTexture;
  private readonly starTex: CanvasTexture;
  private readonly coreTex: CanvasTexture;
  private readonly smokeTex: CanvasTexture;

  private readonly flashGroup = new Group();
  private readonly plumeGeo: PlaneGeometry;
  private readonly starGeo: PlaneGeometry;
  private readonly plumeMat: MeshBasicMaterial;
  private readonly starMat: MeshBasicMaterial;
  private readonly coreMat: SpriteMaterial;
  private readonly flashLight: PointLight;

  private readonly shellGeo: LatheGeometry;
  private readonly shellMat: MeshStandardMaterial;
  private readonly shells: ShellState[] = [];
  private readonly smokes: SmokeState[] = [];
  private readonly pendingEjections: PendingEjection[] = [];

  private flashStart = -10_000;
  private flashPending = false;
  private flashScale = 1.0;
  private rngState = 0x17049;

  constructor() {
    this.plumeTex = createPlumeTexture();
    this.starTex = createStarTexture();
    this.coreTex = createCoreTexture();
    this.smokeTex = createSmokeTexture();

    // Plume planes: extend along -X from anchor (center at x = -0.60, length 1.25)
    this.plumeGeo = new PlaneGeometry(1.25, 0.66);
    this.plumeGeo.translate(-0.60, 0, 0);
    this.plumeMat = new MeshBasicMaterial({
      map: this.plumeTex,
      color: 0xffffff,
      transparent: true,
      opacity: 0,
      blending: NormalBlending,
      depthWrite: false,
      side: DoubleSide,
      toneMapped: false,
    });
    for (let i = 0; i < 3; i++) {
      const plane = new Mesh(this.plumeGeo, this.plumeMat);
      plane.rotation.x = (Math.PI / 3) * i;
      this.flashGroup.add(plane);
    }

    // Radial star-crown planes perpendicular to bore (YZ plane)
    this.starGeo = new PlaneGeometry(1.02, 1.02);
    this.starGeo.rotateY(Math.PI / 2);
    this.starMat = new MeshBasicMaterial({
      map: this.starTex,
      color: 0xffffff,
      transparent: true,
      opacity: 0,
      blending: NormalBlending,
      depthWrite: false,
      side: DoubleSide,
      toneMapped: false,
    });
    for (let i = 0; i < 2; i++) {
      const star = new Mesh(this.starGeo, this.starMat);
      star.position.x = -0.04;
      star.rotation.x = i * (Math.PI / 6);
      this.flashGroup.add(star);
    }

    this.coreMat = new SpriteMaterial({
      map: this.coreTex,
      color: 0xffffff,
      transparent: true,
      opacity: 0,
      blending: NormalBlending,
      depthWrite: false,
      toneMapped: false,
    });
    const coreSprite = new Sprite(this.coreMat);
    coreSprite.position.x = -0.08;
    coreSprite.scale.setScalar(0.76);
    this.flashGroup.add(coreSprite);

    this.flashLight = new PointLight(0xffa63b, 0, 6.0, 1.5);
    this.flashLight.position.set(-0.22, 0.04, 0.08);
    this.flashGroup.add(this.flashLight);
    this.flashGroup.visible = false;
    this.muzzleGroup.add(this.flashGroup);

    // Pool of 10 3D brass shell casings in free-flight worldGroup
    this.shellGeo = createBrassShellGeometry();
    this.shellMat = new MeshStandardMaterial({
      color: 0xe6be5c,
      metalness: 0.92,
      roughness: 0.22,
    });
    for (let i = 0; i < 10; i++) {
      const mesh = new Mesh(this.shellGeo, this.shellMat);
      mesh.visible = false;
      this.worldGroup.add(mesh);
      this.shells.push({
        mesh,
        active: false,
        age: 0,
        lifetime: 0.85,
        baseScale: 1.0,
        vel: new Vector3(),
        angVel: new Vector3(),
      });
    }

    // Pool of 12 smoke wisps in free-flight worldGroup
    for (let i = 0; i < 12; i++) {
      const material = new SpriteMaterial({
        map: this.smokeTex,
        color: 0xd9dee6,
        transparent: true,
        opacity: 0,
        blending: NormalBlending,
        depthWrite: false,
      });
      const sprite = new Sprite(material);
      sprite.visible = false;
      this.worldGroup.add(sprite);
      this.smokes.push({
        sprite,
        material,
        active: false,
        age: 0,
        lifetime: 0.55,
        startScale: 0.24,
        endScale: 0.95,
        baseOpacity: 0.24,
        vel: new Vector3(),
      });
    }
  }

  private nextRand() {
    this.rngState = (Math.imul(1664525, this.rngState) + 1013904223) >>> 0;
    return this.rngState / 4294967296;
  }

  private randRange(min: number, max: number) {
    return min + (max - min) * this.nextRand();
  }

  trigger(modelId: string) {
    const ballistics = getModelBallistics(modelId);
    this.flashPending = true;
    this.flashScale = ballistics.flashScale * this.randRange(0.90, 1.14);
    this.flashGroup.position.set(...ballistics.muzzle);
    this.flashGroup.rotation.x = this.randRange(0, Math.PI * 2);
    this.flashGroup.visible = true;

    // Emit 2 muzzle smoke wisps
    for (let i = 0; i < 2; i++) {
      this.spawnSmoke(
        ballistics.muzzle[0] - 0.14 - i * 0.12,
        ballistics.muzzle[1] + this.randRange(-0.02, 0.05),
        ballistics.muzzle[2] + this.randRange(-0.03, 0.03),
        this.randRange(-1.35, -0.75),
        this.randRange(0.45, 0.85),
        this.randRange(-0.18, 0.18),
        0.24,
        this.randRange(0.85, 1.2),
        this.randRange(0.48, 0.65),
        this.randRange(0.18, 0.26),
      );
    }

    if (ballistics.ejectsShell) {
      this.pendingEjections.push({ delayMs: 24, triggeredAt: null, ballistics });
    }
  }

  private spawnShell(b: ModelBallistics) {
    const slot = this.shells.find(s => !s.active) ?? this.shells.reduce((oldest, cur) => (cur.age > oldest.age ? cur : oldest));
    slot.active = true;
    slot.age = 0;
    slot.lifetime = 0.85;
    slot.baseScale = b.shellScale ?? 1.0;
    slot.mesh.visible = true;
    slot.mesh.position.set(
      b.ejectionPort[0] + this.randRange(-0.04, 0.04),
      b.ejectionPort[1] + this.randRange(-0.02, 0.04),
      b.ejectionPort[2] - 0.03,
    );
    slot.mesh.rotation.set(this.randRange(-0.4, 0.4), this.randRange(-0.5, 0.5), Math.PI * 0.45);
    slot.mesh.scale.setScalar(slot.baseScale);
    slot.vel.set(
      this.randRange(2.1, 2.9),
      this.randRange(3.3, 4.0),
      -this.randRange(2.2, 3.0),
    );
    const sx = this.nextRand() < 0.5 ? -1 : 1;
    const sz = this.nextRand() < 0.5 ? -1 : 1;
    slot.angVel.set(
      sx * this.randRange(18, 28),
      this.randRange(-14, 14),
      sz * this.randRange(15, 24),
    );

    // Subtle ejection port smoke wisp
    this.spawnSmoke(
      b.ejectionPort[0],
      b.ejectionPort[1] + 0.04,
      b.ejectionPort[2] - 0.04,
      this.randRange(0.2, 0.55),
      this.randRange(0.75, 1.15),
      -this.randRange(0.45, 0.85),
      0.16,
      0.55,
      0.46,
      0.18,
    );
  }

  private spawnSmoke(
    x: number, y: number, z: number,
    vx: number, vy: number, vz: number,
    startScale: number, endScale: number, lifetime: number, baseOpacity: number,
  ) {
    const slot = this.smokes.find(s => !s.active) ?? this.smokes.reduce((oldest, cur) => (cur.age > oldest.age ? cur : oldest));
    slot.active = true;
    slot.age = 0;
    slot.lifetime = lifetime;
    slot.startScale = startScale;
    slot.endScale = endScale;
    slot.baseOpacity = baseOpacity;
    slot.vel.set(vx, vy, vz);
    slot.sprite.position.set(x, y, z);
    slot.sprite.scale.setScalar(startScale);
    slot.material.opacity = baseOpacity;
    slot.sprite.visible = true;
  }

  update(now: number, dt: number): boolean {
    let active = false;

    if (this.flashPending) {
      this.flashStart = now;
      this.flashPending = false;
    }

    // 1. Muzzle flash envelope (0..115ms)
    const flashAge = now - this.flashStart;
    if (flashAge >= 0 && flashAge < FLASH_DURATION_MS) {
      active = true;
      const t = MathUtils.clamp(flashAge / FLASH_DURATION_MS, 0, 1);
      const fadeArg = Math.max(0, 1 - (t - 0.28) / 0.72);
      const intensity = t < 0.28 ? MathUtils.lerp(0.75, 1.0, t / 0.28) : Math.pow(fadeArg, 1.6);
      const s = this.flashScale * (0.88 + 0.34 * Math.sin(Math.min(t * 2.2, 1) * Math.PI * 0.5));
      this.flashGroup.visible = true;
      this.flashGroup.scale.setScalar(s);
      this.plumeMat.opacity = intensity * 0.96;
      this.starMat.opacity = intensity * 0.90;
      this.coreMat.opacity = intensity;
      this.flashLight.intensity = intensity * 16.0;
    } else if (this.flashGroup.visible) {
      this.flashGroup.visible = false;
      this.flashLight.intensity = 0;
    }

    // 2. Pending shell ejections (latched cleanly to rAF clock)
    for (let i = this.pendingEjections.length - 1; i >= 0; i--) {
      active = true;
      const entry = this.pendingEjections[i];
      if (entry.triggeredAt === null) entry.triggeredAt = now;
      if (now - entry.triggeredAt >= entry.delayMs) {
        this.pendingEjections.splice(i, 1);
        this.spawnShell(entry.ballistics);
      }
    }

    // 3. Ejecting 3D brass casings
    const clampedDt = Math.min(dt, 0.05);
    for (const s of this.shells) {
      if (!s.active) continue;
      s.age += clampedDt;
      if (s.age >= s.lifetime) {
        s.active = false;
        s.mesh.visible = false;
        continue;
      }
      active = true;
      s.vel.y -= 14.5 * clampedDt;
      s.mesh.position.addScaledVector(s.vel, clampedDt);
      s.mesh.rotation.x += s.angVel.x * clampedDt;
      s.mesh.rotation.y += s.angVel.y * clampedDt;
      s.mesh.rotation.z += s.angVel.z * clampedDt;
      if (s.age > s.lifetime - 0.14) {
        const fade = MathUtils.clamp((s.lifetime - s.age) / 0.14, 0.05, 1);
        s.mesh.scale.setScalar(fade * s.baseScale);
      }
    }

    // 4. Smoke wisps
    for (const p of this.smokes) {
      if (!p.active) continue;
      p.age += clampedDt;
      if (p.age >= p.lifetime) {
        p.active = false;
        p.sprite.visible = false;
        continue;
      }
      active = true;
      const t = p.age / p.lifetime;
      p.vel.multiplyScalar(Math.max(0, 1 - 2.6 * clampedDt));
      p.vel.y += 0.35 * clampedDt;
      p.sprite.position.addScaledVector(p.vel, clampedDt);
      p.sprite.scale.setScalar(MathUtils.lerp(p.startScale, p.endScale, Math.sqrt(t)));
      p.material.opacity = p.baseOpacity * (1 - t) * (1 - t);
    }

    return active;
  }

  reset() {
    this.flashStart = -10_000;
    this.flashPending = false;
    this.flashGroup.visible = false;
    this.flashLight.intensity = 0;
    this.pendingEjections.length = 0;
    for (const s of this.shells) {
      s.active = false;
      s.mesh.visible = false;
    }
    for (const p of this.smokes) {
      p.active = false;
      p.sprite.visible = false;
    }
  }

  dispose() {
    this.reset();
    this.plumeGeo.dispose();
    this.starGeo.dispose();
    this.shellGeo.dispose();
    this.plumeMat.dispose();
    this.starMat.dispose();
    this.coreMat.dispose();
    this.shellMat.dispose();
    for (const p of this.smokes) p.material.dispose();
    this.plumeTex.dispose();
    this.starTex.dispose();
    this.coreTex.dispose();
    this.smokeTex.dispose();
    this.flashLight.dispose();
  }
}
