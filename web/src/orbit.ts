import { Euler, MathUtils, Quaternion, Vector3 } from 'three';

const xAxis = new Vector3(1,0,0);
const zAxis = new Vector3(0,0,1);
const worldAlignment = new Quaternion().setFromAxisAngle(xAxis, -Math.PI / 2);

export function deviceRotation(alpha: number, beta: number, gamma: number, screenAngle: number) {
  const radians = MathUtils.degToRad;
  return new Quaternion()
    .setFromEuler(new Euler(radians(beta),radians(alpha),radians(-gamma),'YXZ'))
    .multiply(worldAlignment)
    .multiply(new Quaternion().setFromAxisAngle(zAxis,-radians(screenAngle)));
}

export class ExhibitOrbit {
  private readonly source = new Quaternion();
  private readonly reference = new Quaternion();
  private readonly base = new Quaternion();
  private readonly held = new Quaternion();
  private readonly relative = new Quaternion();
  private readonly delta = new Quaternion();
  private readonly angles = new Euler(0,0,0,'YXZ');
  private holding = false;
  yaw = 0;
  pitch = 0;

  get facing() {
    if (this.holding) return this.held;
    return this.relative.copy(this.reference).invert().multiply(this.source).premultiply(this.base);
  }

  setDevice(rotation: Quaternion) { this.source.copy(rotation); }

  turn(yaw: number, pitch: number) {
    this.yaw = (this.yaw + yaw) % 360;
    this.pitch = (this.pitch + pitch) % 360;
    this.source.setFromEuler(this.angles.set(MathUtils.degToRad(this.pitch),MathUtils.degToRad(this.yaw),0,'YXZ'));
  }

  useSource(rotation: Quaternion) {
    this.base.copy(this.facing);
    this.source.copy(rotation);
    this.reference.copy(rotation);
  }

  reset() {
    this.reference.copy(this.source);
    this.base.identity();
    this.held.identity();
  }

  hold() {
    if (this.holding) return;
    this.held.copy(this.facing);
    this.holding = true;
  }

  drag(dx: number, dy: number) {
    this.held.multiply(this.delta.setFromEuler(this.angles.set(dy,dx,0,'YXZ'))).normalize();
  }

  release() {
    if (!this.holding) return;
    this.base.copy(this.held);
    this.reference.copy(this.source);
    this.holding = false;
  }

  perspective(exploded: boolean, result: Quaternion) {
    const observation = this.facing;
    if (exploded) return result.copy(observation);
    this.angles.setFromQuaternion(observation,'YXZ');
    return result.setFromEuler(this.angles.set(MathUtils.clamp(this.angles.x,-.175,.175),MathUtils.clamp(this.angles.y,-.314,.314),0,'YXZ'));
  }
}
