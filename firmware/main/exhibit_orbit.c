#include "exhibit_orbit.h"
#include <math.h>

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

quat_t quat_identity(void)
{
    return (quat_t){0.0f, 0.0f, 0.0f, 1.0f};
}

quat_t quat_norm(quat_t q)
{
    float l = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (l < 1e-6f) {
        return quat_identity();
    }
    float inv = 1.0f / l;
    return (quat_t){q.x * inv, q.y * inv, q.z * inv, q.w * inv};
}

quat_t quat_conj(quat_t q)
{
    return (quat_t){-q.x, -q.y, -q.z, q.w};
}

quat_t quat_mul(quat_t a, quat_t b)
{
    return (quat_t){
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

quat_t quat_slerp(quat_t a, quat_t b, float t)
{
    if (t <= 0.0f) return a;
    if (t >= 1.0f) return b;
    float cos_half = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (cos_half < 0.0f) {
        b.x = -b.x; b.y = -b.y; b.z = -b.z; b.w = -b.w;
        cos_half = -cos_half;
    }
    if (cos_half >= 0.9995f) {
        return quat_norm((quat_t){
            a.x + t * (b.x - a.x),
            a.y + t * (b.y - a.y),
            a.z + t * (b.z - a.z),
            a.w + t * (b.w - a.w),
        });
    }
    float half = acosf(clampf(cos_half, -1.0f, 1.0f));
    float sin_half = sqrtf(1.0f - cos_half * cos_half);
    float ra = sinf((1.0f - t) * half) / sin_half;
    float rb = sinf(t * half) / sin_half;
    return (quat_t){
        a.x * ra + b.x * rb,
        a.y * ra + b.y * rb,
        a.z * ra + b.z * rb,
        a.w * ra + b.w * rb,
    };
}

/* Matches Three.js Euler(..., 'YXZ') -> Quaternion.setFromEuler */
quat_t quat_from_euler_yxz(float x, float y, float z)
{
    float c1 = cosf(x * 0.5f), s1 = sinf(x * 0.5f);
    float c2 = cosf(y * 0.5f), s2 = sinf(y * 0.5f);
    float c3 = cosf(z * 0.5f), s3 = sinf(z * 0.5f);
    return (quat_t){
        s1 * c2 * c3 + c1 * s2 * s3,
        c1 * s2 * c3 - s1 * c2 * s3,
        c1 * c2 * s3 - s1 * s2 * c3,
        c1 * c2 * c3 + s1 * s2 * s3,
    };
}

/* Matches Three.js Matrix4.makeRotationFromQuaternion + Euler.setFromRotationMatrix(..., 'YXZ') */
void euler_yxz_from_quat(quat_t q, float *x, float *y, float *z)
{
    float m13 = 2.0f * (q.x * q.z + q.w * q.y);
    float m23 = 2.0f * (q.y * q.z - q.w * q.x);
    float m33 = 1.0f - 2.0f * (q.x * q.x + q.y * q.y);
    float m21 = 2.0f * (q.x * q.y + q.w * q.z);
    float m22 = 1.0f - 2.0f * (q.x * q.x + q.z * q.z);
    float m12 = 2.0f * (q.x * q.y - q.w * q.z);
    float m11 = 1.0f - 2.0f * (q.y * q.y + q.z * q.z);

    float ex = asinf(-clampf(m23, -1.0f, 1.0f));
    float ey, ez;
    if (fabsf(m23) < 0.9999999f) {
        ey = atan2f(m13, m33);
        ez = atan2f(m21, m22);
    } else {
        ey = atan2f(-m12, m11);
        ez = 0.0f;
    }
    if (x) *x = ex;
    if (y) *y = ey;
    if (z) *z = ez;
}

void exhibit_orbit_init(exhibit_orbit_t *o)
{
    o->source = quat_identity();
    o->reference = quat_identity();
    o->base = quat_identity();
    o->held = quat_identity();
    o->holding = false;
}

void exhibit_orbit_set_device(exhibit_orbit_t *o, quat_t q)
{
    o->source = quat_norm(q);
}

quat_t exhibit_orbit_facing(const exhibit_orbit_t *o)
{
    if (o->holding) {
        return o->held;
    }
    /* base * conj(reference) * source */
    quat_t rel = quat_mul(quat_conj(o->reference), o->source);
    return quat_norm(quat_mul(o->base, rel));
}

void exhibit_orbit_reset(exhibit_orbit_t *o)
{
    o->reference = o->source;
    o->base = quat_identity();
    o->held = quat_identity();
}

void exhibit_orbit_hold(exhibit_orbit_t *o)
{
    if (o->holding) return;
    o->held = exhibit_orbit_facing(o);
    o->holding = true;
}

void exhibit_orbit_drag(exhibit_orbit_t *o, float dx, float dy)
{
    quat_t delta = quat_from_euler_yxz(dy, dx, 0.0f);
    o->held = quat_norm(quat_mul(o->held, delta));
}

void exhibit_orbit_release(exhibit_orbit_t *o)
{
    if (!o->holding) return;
    o->base = o->held;
    o->reference = o->source;
    o->holding = false;
}

quat_t exhibit_orbit_perspective(const exhibit_orbit_t *o, bool exploded)
{
    quat_t obs = exhibit_orbit_facing(o);
    if (exploded) {
        return obs;
    }
    float ex, ey, ez;
    euler_yxz_from_quat(obs, &ex, &ey, &ez);
    return quat_from_euler_yxz(clampf(ex, -0.175f, 0.175f), clampf(ey, -0.314f, 0.314f), 0.0f);
}
