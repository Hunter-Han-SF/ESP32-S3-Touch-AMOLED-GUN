#include "board_hw.h"
#include <math.h>
#include <stdatomic.h>
#include "board_display.h"
#include "bsp/esp-bsp.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "board_hw";

enum {
    PMIC_ADDR = 0x34, PMIC_ID = 0x03, PMIC_ID_VALUE = 0x4a,
    PMIC_IRQ_ENABLE2 = 0x41, PMIC_IRQ_STATUS2 = 0x49, PMIC_KEY_SHORT = 1 << 3,

    IMU_ADDR = 0x6b, IMU_ID = 0x00, IMU_ID_VALUE = 0x05,
    IMU_CTRL1 = 0x02, IMU_CTRL2 = 0x03, IMU_CTRL3 = 0x04,
    IMU_CTRL5 = 0x06, IMU_CTRL7 = 0x08, IMU_STATUS0 = 0x2e, IMU_AX_L = 0x35,
};

static QueueHandle_t s_ev_queue;
static i2c_master_dev_handle_t s_pmic;
static i2c_master_dev_handle_t s_imu;
static atomic_bool s_asleep;
static atomic_bool s_imu_reset_dt;

static portMUX_TYPE s_imu_mux = portMUX_INITIALIZER_UNLOCKED;
static quat_t s_imu_q = {0.0f, 0.0f, 0.0f, 1.0f};
static bool s_imu_valid = false;
static uint32_t s_imu_samples = 0;

static esp_err_t i2c_read_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_transmit_receive(dev, &reg, 1, buf, len, 20);
}

static esp_err_t i2c_write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val)
{
    const uint8_t cmd[2] = {reg, val};
    return i2c_master_transmit(dev, cmd, sizeof(cmd), 20);
}

static i2c_master_dev_handle_t attach_dev(i2c_master_bus_handle_t bus, uint8_t addr, uint8_t id_reg, uint8_t expected)
{
    if (!bus) return NULL;
    if (i2c_master_probe(bus, addr, 20) != ESP_OK) return NULL;
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 400000,
    };
    i2c_master_dev_handle_t dev = NULL;
    if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK) return NULL;
    uint8_t id = 0;
    if (i2c_read_reg(dev, id_reg, &id, 1) == ESP_OK && id == expected) {
        return dev;
    }
    i2c_master_bus_rm_device(dev);
    return NULL;
}

static void push_ev(board_ev_t ev)
{
    if (s_ev_queue) {
        xQueueSend(s_ev_queue, &ev, 0);
    }
}

/* GPIO button debounce & long-press tracking (GPIO0=BOOT, GPIO18=KEY) */
typedef struct {
    gpio_num_t pin;
    bool allow_long;
    bool raw;
    bool pressed;
    bool long_sent;
    uint32_t changed_ms;
    uint32_t pressed_ms;
} btn_state_t;

static void sample_btn(btn_state_t *b, uint32_t now_ms, bool asleep, board_ev_t short_ev, board_ev_t long_ev)
{
    bool down = (gpio_get_level(b->pin) == 0);
    if (down != b->raw) {
        b->raw = down;
        b->changed_ms = now_ms;
    }
    if (b->pressed != down && (now_ms - b->changed_ms) >= 25u) {
        b->pressed = down;
        if (down) {
            b->pressed_ms = b->changed_ms;
            b->long_sent = false;
        } else {
            if (!b->long_sent && !asleep) {
                push_ev((b->allow_long && (b->changed_ms - b->pressed_ms) >= 600u) ? long_ev : short_ev);
            }
        }
    }
    if (b->allow_long && down && b->pressed && !b->long_sent && (now_ms - b->pressed_ms) >= 600u) {
        b->long_sent = true;
        if (!asleep) {
            push_ev(long_ev);
        }
    }
}

/* Mahony 6-DOF AHRS aligning world +Y with gravity reaction (upright board = identity). */
typedef struct {
    float q0, q1, q2, q3; /* w, x, y, z */
    float bgx, bgy, bgz;
    float ex_int, ey_int, ez_int;
    bool bias_done;
    bool gravity_seeded;
    bool rotating;
    int bias_count;
    float bias_sum[3];
    int startup_ticks;
} ahrs_t;

static void ahrs_init(ahrs_t *a)
{
    a->q0 = 1.0f; a->q1 = 0.0f; a->q2 = 0.0f; a->q3 = 0.0f;
    a->bgx = a->bgy = a->bgz = 0.0f;
    a->ex_int = a->ey_int = a->ez_int = 0.0f;
    a->bias_done = false;
    a->gravity_seeded = false;
    a->rotating = false;
    a->bias_count = 0;
    a->bias_sum[0] = a->bias_sum[1] = a->bias_sum[2] = 0.0f;
    a->startup_ticks = 0;
}

static void ahrs_update(ahrs_t *a, float gx, float gy, float gz, float ax, float ay, float az, float dt)
{
    const float deg2rad = 3.14159265f / 180.0f;

    /* Initial stationary gyro bias calibration over first ~25 samples */
    if (!a->bias_done) {
        float gmag = fabsf(gx) + fabsf(gy) + fabsf(gz);
        if (gmag < 25.0f) {
            a->bias_sum[0] += gx;
            a->bias_sum[1] += gy;
            a->bias_sum[2] += gz;
            a->bias_count++;
            if (a->bias_count >= 25) {
                a->bgx = a->bias_sum[0] / 25.0f;
                a->bgy = a->bias_sum[1] / 25.0f;
                a->bgz = a->bias_sum[2] / 25.0f;
                a->bias_done = true;
            }
        }
    }

    float cx = gx - a->bgx;
    float cy = gy - a->bgy;
    float cz = gz - a->bgz;
    /* Small deadband suppresses stationary yaw micro-drift */
    if (fabsf(cx) < 0.65f) cx = 0.0f;
    if (fabsf(cy) < 0.65f) cy = 0.0f;
    if (fabsf(cz) < 0.65f) cz = 0.0f;
    a->rotating = cx != 0.0f || cy != 0.0f || cz != 0.0f;

    float rx = cx * deg2rad;
    float ry = cy * deg2rad;
    float rz = cz * deg2rad;

    float anorm = sqrtf(ax * ax + ay * ay + az * az);
    if (anorm > 0.75f && anorm < 1.25f) {
        float inv_a = 1.0f / anorm;
        float nax = ax * inv_a;
        float nay = ay * inv_a;
        float naz = az * inv_a;

        /* Set the current resting angle before the UI takes its first reference. */
        if (!a->gravity_seeded) {
            float w = 1.0f + nay;
            float length = sqrtf(w * w + nax * nax + naz * naz);
            if (length > 1e-5f) {
                a->q0 = w / length;
                a->q1 = -naz / length;
                a->q2 = 0;
                a->q3 = nax / length;
            } else {
                /* Measured up points directly opposite world +Y. */
                a->q0 = 0; a->q1 = 1; a->q2 = 0; a->q3 = 0;
            }
            a->ex_int = a->ey_int = a->ez_int = 0;
            a->gravity_seeded = true;
        }
        /* Estimated +Y world direction in body frame = 2nd column of R^T = (vx, vy, vz) */
        float q0 = a->q0, q1 = a->q1, q2 = a->q2, q3 = a->q3;
        float vx = 2.0f * (q1 * q2 + q0 * q3);
        float vy = q0 * q0 - q1 * q1 + q2 * q2 - q3 * q3;
        float vz = 2.0f * (q2 * q3 - q0 * q1);

        /* Error is cross(measured_up, estimated_up) */
        float ex = nay * vz - naz * vy;
        float ey = naz * vx - nax * vz;
        float ez = nax * vy - nay * vx;

        float kp = (a->startup_ticks < 25) ? 8.0f : 0.9f;
        const float ki = 0.02f;
        a->ex_int += ex * ki * dt;
        a->ey_int += ey * ki * dt;
        a->ez_int += ez * ki * dt;
        rx += kp * ex + a->ex_int;
        ry += kp * ey + a->ey_int;
        rz += kp * ez + a->ez_int;
    }

    a->startup_ticks++;

    float q0 = a->q0, q1 = a->q1, q2 = a->q2, q3 = a->q3;
    float half_dt = 0.5f * dt;
    float nq0 = q0 + (-q1 * rx - q2 * ry - q3 * rz) * half_dt;
    float nq1 = q1 + ( q0 * rx + q2 * rz - q3 * ry) * half_dt;
    float nq2 = q2 + ( q0 * ry - q1 * rz + q3 * rx) * half_dt;
    float nq3 = q3 + ( q0 * rz + q1 * ry - q2 * rx) * half_dt;

    float inv_q = 1.0f / sqrtf(nq0 * nq0 + nq1 * nq1 + nq2 * nq2 + nq3 * nq3);
    a->q0 = nq0 * inv_q;
    a->q1 = nq1 * inv_q;
    a->q2 = nq2 * inv_q;
    a->q3 = nq3 * inv_q;
}

static inline int16_t le_i16(const uint8_t *p)
{
    return (int16_t)((uint16_t)p[1] << 8 | p[0]);
}

static void hw_task(void *arg)
{
    (void)arg;
    btn_state_t boot_btn = {.pin = GPIO_NUM_0, .allow_long = false};
    btn_state_t key_btn = {.pin = GPIO_NUM_18, .allow_long = true};
    boot_btn.raw = boot_btn.pressed = (gpio_get_level(GPIO_NUM_0) == 0);
    key_btn.raw = key_btn.pressed = (gpio_get_level(GPIO_NUM_18) == 0);

    ahrs_t ahrs;
    ahrs_init(&ahrs);
    quat_t display_pose = quat_identity(), previous_sample = quat_identity();
    bool have_previous = false;

    int64_t last_imu_us = esp_timer_get_time();
    uint32_t next_pwr_ms = 0;
    bool ack_pending = false;

    for (;;) {
        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        bool asleep = atomic_load(&s_asleep);

        /* 1. Poll physical GPIO buttons (100 Hz) */
        sample_btn(&boot_btn, now_ms, asleep, BOARD_EV_BOOT_SHORT, BOARD_EV_BOOT_SHORT);
        sample_btn(&key_btn, now_ms, asleep, BOARD_EV_KEY_SHORT, BOARD_EV_KEY_LONG);

        /* 2. Poll AXP2101 PWR short press (20 Hz) */
        if (s_pmic && now_ms >= next_pwr_ms) {
            next_pwr_ms = now_ms + 50u;
            uint8_t st = 0;
            if (i2c_read_reg(s_pmic, PMIC_IRQ_STATUS2, &st, 1) == ESP_OK) {
                bool pressed = (st & PMIC_KEY_SHORT) != 0;
                bool fresh = pressed && !ack_pending;
                if (pressed) {
                    ack_pending = (i2c_write_reg(s_pmic, PMIC_IRQ_STATUS2, PMIC_KEY_SHORT) != ESP_OK);
                } else {
                    ack_pending = false;
                }
                if (fresh) {
                    push_ev(BOARD_EV_PWR_SHORT);
                }
            }
        }

        /* 3. Poll QMI8658 6-axis IMU at ~100 Hz while awake */
        if (s_imu && !asleep) {
            if (atomic_exchange(&s_imu_reset_dt, false)) {
                last_imu_us = esp_timer_get_time();
                ahrs.gravity_seeded = false;
                have_previous = false;
            }
            uint8_t status0 = 0;
            if (i2c_read_reg(s_imu, IMU_STATUS0, &status0, 1) == ESP_OK && (status0 & 0x03)) {
                uint8_t raw[12];
                if (i2c_read_reg(s_imu, IMU_AX_L, raw, sizeof(raw)) == ESP_OK) {
                    int64_t now_us = esp_timer_get_time();
                    float dt = (float)(now_us - last_imu_us) * 1e-6f;
                    last_imu_us = now_us;
                    if (dt > 0.001f && dt < 0.10f) {
                        float ax = le_i16(raw + 0) / 8192.0f;
                        float ay = le_i16(raw + 2) / 8192.0f;
                        float az = le_i16(raw + 4) / 8192.0f;
                        float gx = le_i16(raw + 6) / 64.0f;
                        float gy = le_i16(raw + 8) / 64.0f;
                        float gz = le_i16(raw + 10) / 64.0f;
                        ahrs_update(&ahrs, gx, gy, gz, ax, ay, az, dt);
                        bool valid = ahrs.gravity_seeded && ahrs.startup_ticks >= 25;
                        if (valid) {
                            quat_t fused = {ahrs.q1, ahrs.q2, ahrs.q3, ahrs.q0};
                            /* Let gravity corrections settle at rest. Only physical rotation
                             * moves the exhibit, starting from the latest fused sample. */
                            if (have_previous && ahrs.rotating) {
                                quat_t delta = quat_mul(quat_conj(previous_sample), fused);
                                display_pose = quat_norm(quat_mul(display_pose, delta));
                            }
                            previous_sample = fused;
                            have_previous = true;
                        }
                        portENTER_CRITICAL(&s_imu_mux);
                        s_imu_q = display_pose;
                        s_imu_valid = valid;
                        s_imu_samples++;
                        portEXIT_CRITICAL(&s_imu_mux);
                    }
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

esp_err_t board_hw_start(void)
{
    s_ev_queue = xQueueCreate(16, sizeof(board_ev_t));
    if (!s_ev_queue) return ESP_ERR_NO_MEM;

    const gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << GPIO_NUM_0) | (1ULL << GPIO_NUM_18),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn_cfg));

    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();

    s_pmic = attach_dev(bus, PMIC_ADDR, PMIC_ID, PMIC_ID_VALUE);
    if (s_pmic) {
        uint8_t en2 = 0;
        if (i2c_read_reg(s_pmic, PMIC_IRQ_ENABLE2, &en2, 1) == ESP_OK) {
            i2c_write_reg(s_pmic, PMIC_IRQ_STATUS2, PMIC_KEY_SHORT);
            i2c_write_reg(s_pmic, PMIC_IRQ_ENABLE2, en2 | PMIC_KEY_SHORT);
        }
        ESP_LOGI(TAG, "AXP2101 PMIC ready (0x%02X)", PMIC_ADDR);
    } else {
        ESP_LOGW(TAG, "AXP2101 PMIC not detected");
    }

    s_imu = attach_dev(bus, IMU_ADDR, IMU_ID, IMU_ID_VALUE);
    if (s_imu) {
        bool ok = i2c_write_reg(s_imu, IMU_CTRL7, 0x00) == ESP_OK
               && i2c_write_reg(s_imu, IMU_CTRL1, 0x40) == ESP_OK  /* ADDR_AI */
               && i2c_write_reg(s_imu, IMU_CTRL2, 0x15) == ESP_OK  /* +/-4g, 250 Hz */
               && i2c_write_reg(s_imu, IMU_CTRL3, 0x55) == ESP_OK  /* +/-512 dps, 224 Hz */
               && i2c_write_reg(s_imu, IMU_CTRL5, 0x11) == ESP_OK  /* Accel + Gyro LPF mode 0 */
               && i2c_write_reg(s_imu, IMU_CTRL7, 0x03) == ESP_OK; /* Enable Accel + Gyro */
        if (ok) {
            ESP_LOGI(TAG, "QMI8658 6-DOF IMU ready (0x%02X, +/-4g, +/-512dps, ~224Hz)", IMU_ADDR);
        } else {
            ESP_LOGW(TAG, "QMI8658 register init failed");
            i2c_master_bus_rm_device(s_imu);
            s_imu = NULL;
        }
    } else {
        ESP_LOGW(TAG, "QMI8658 IMU not detected");
    }

    return xTaskCreatePinnedToCore(hw_task, "board_hw", 4096, NULL, 4, NULL, 0) == pdPASS
        ? ESP_OK : ESP_ERR_NO_MEM;
}

bool board_hw_poll_event(board_ev_t *ev)
{
    if (!s_ev_queue || !ev) return false;
    return xQueueReceive(s_ev_queue, ev, 0) == pdTRUE;
}

void board_hw_get_imu(quat_t *out_q, bool *out_valid, uint32_t *out_samples)
{
    portENTER_CRITICAL(&s_imu_mux);
    if (out_q) *out_q = s_imu_q;
    if (out_valid) *out_valid = s_imu_valid;
    if (out_samples) *out_samples = s_imu_samples;
    portEXIT_CRITICAL(&s_imu_mux);
}

void board_hw_set_sleep(bool asleep)
{
    bool prev = atomic_exchange(&s_asleep, asleep);
    if (prev && !asleep) {
        atomic_store(&s_imu_reset_dt, true);
    }
}
