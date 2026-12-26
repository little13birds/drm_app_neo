#pragma once
#include <stdbool.h>

void ui_battery_init(void);
void ui_battery_destroy(void);
bool ui_battery_get_state(int *capacity_out, bool *charging_out);
void ui_battery_raise(void);