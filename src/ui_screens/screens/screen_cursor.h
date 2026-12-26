#pragma once

#include "lvgl.h"

lv_obj_t *screen_cursor_create(void);
void      screen_cursor_tick(void);
void      screen_cursor_release(void);
