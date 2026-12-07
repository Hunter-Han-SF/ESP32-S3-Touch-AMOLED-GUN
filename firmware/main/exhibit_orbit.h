#pragma once

#include <stdbool.h>

typedef struct {
    float x, y, z, w;
} quat_t;

typedef struct {
    quat_t source;
    quat_t reference;
    quat_t base;
    quat_t held;
    bool holding;
} exhibit_orbit_t;

quat_t quat_identity(void);
quat_t quat_norm(quat_t q);
quat_t quat_conj(quat_t q);
quat_t quat_mul(quat_t a, quat_t b);
quat_t quat_slerp(quat_t a, quat_t b, float t);
quat_t quat_from_euler_yxz(float x, float y, float z);
void euler_yxz_from_quat(quat_t q, float *x, float *y, float *z);

void exhibit_orbit_init(exhibit_orbit_t *o);
void exhibit_orbit_set_device(exhibit_orbit_t *o, quat_t q);
quat_t exhibit_orbit_facing(const exhibit_orbit_t *o);
void exhibit_orbit_reset(exhibit_orbit_t *o);
void exhibit_orbit_hold(exhibit_orbit_t *o);
void exhibit_orbit_drag(exhibit_orbit_t *o, float dx, float dy);
void exhibit_orbit_release(exhibit_orbit_t *o);
quat_t exhibit_orbit_perspective(const exhibit_orbit_t *o, bool exploded);
