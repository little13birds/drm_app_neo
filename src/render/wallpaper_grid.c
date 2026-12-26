#include "render/wallpaper_grid.h"

#include <math.h>
#include "wp_asset.h"

static vec3_t to_board(vec3_t value)
{
    return (vec3_t){-value.y, value.x, value.z};
}

static unsigned pick_axis(float value, unsigned cells, unsigned current)
{
    float target = (value + 1.0f) * 0.5f * (float)(cells - 1);
    return fabsf(target - current) > 0.68f ? (unsigned)lroundf(target) : current;
}

unsigned wallpaper_grid_sample(wallpaper_grid_state_t *state, const wallpaper_grid_t *grid,
                               uint64_t now, bool skip)
{
    if (!state->online) {
        if (now < state->next_probe_ms)
            return grid->center;
        state->next_probe_ms = now + 1500;
        if (!imu_sensor_open(&state->sensor))
            return grid->center;
        state->online = true;
        state->last_sample_ms = 0;
        state->has_filter = false;
        state->x = grid->center % grid->columns;
        state->y = grid->center / grid->columns;
        if (!state->cal_loaded) {
            state->cal_loaded = true;
            (void)epass_imu_cal_load(&state->cal);
        }
        vec3_t init_accel = {0}, init_gyro = {0};
        if (!imu_sensor_read(&state->sensor, &init_accel, &init_gyro))
            init_accel = (vec3_t){0, 0, 9.80665f};
        /* Only imu_cube performs global hardware calibration; desktop wallpaper
         * always reuses saved bias (if any) and sets current pose as relative 0. */
        if (state->cal.valid)
            attitude_init_with_bias(&state->attitude, state->cal.gyro_bias, to_board(init_accel));
        else
            attitude_start_uncalibrated(&state->attitude, to_board(init_accel));
    }

    vec3_t accel, gyro;
    if (!imu_sensor_read(&state->sensor, &accel, &gyro)) {
        imu_sensor_close(&state->sensor);
        state->online = false;
        state->next_probe_ms = now + 1500;
        return grid->center;
    }

    float dt = state->last_sample_ms ? (float)(now - state->last_sample_ms) / 1000.0f : 0.0f;
    state->last_sample_ms = now;
    (void)skip;
    if (!state->attitude.ready) {
        if (state->cal.valid)
            attitude_init_with_bias(&state->attitude, state->cal.gyro_bias, to_board(accel));
        else
            attitude_start_uncalibrated(&state->attitude, to_board(accel));
    } else {
        attitude_update(&state->attitude, to_board(accel), to_board(gyro), dt);
    }
    if (!state->attitude.ready)
        return grid->center;

    float speed = wp_recenter_speed(grid->recenter);
    if (speed > 0) attitude_recenter_step(&state->attitude, speed, fminf(dt, 0.1f));
    quat_t pose = attitude_relative(&state->attitude);
    vec3_t eye = quat_rotate(quat_conjugate(pose), (vec3_t){0, 0, 1});
    float x, y;
    wp_project(eye.x, eye.y, grid->tilt_deg, grid->rotated_clockwise ? 90 : 0,
               grid->sensitivity, &x, &y);
    float blend = state->has_filter ? 0.40f : 1.0f;
    state->filtered_x += blend * (x - state->filtered_x);
    state->filtered_y += blend * (y - state->filtered_y);
    state->has_filter = true;
    state->x = pick_axis(state->filtered_x, grid->columns, state->x);
    state->y = pick_axis(state->filtered_y, grid->rows, state->y);
    return state->y * grid->columns + state->x;
}
