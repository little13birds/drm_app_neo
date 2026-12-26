#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    unsigned columns, rows;
    unsigned center;
    float tilt_deg;
    bool rotated_clockwise;
#ifdef EPASS_WALLPAPER_AUDIO
    char uuid[37];
    unsigned recenter, sensitivity;
    unsigned time_frames, timeline_fps;
#endif
} wallpaper_grid_t;

#ifdef EPASS_WALLPAPER_AUDIO
#include "attitude.h"
#include "imu_cal.h"
#include "sensor.h"

typedef struct {
    imu_sensor_t sensor;
    attitude_t attitude;
    epass_imu_cal_t cal;
    bool cal_loaded;
    bool online, has_filter;
    uint64_t last_sample_ms, next_probe_ms;
    float filtered_x, filtered_y;
    unsigned x, y;
} wallpaper_grid_state_t;

unsigned wallpaper_grid_sample(wallpaper_grid_state_t *state, const wallpaper_grid_t *grid,
                               uint64_t now, bool skip);
#endif
