#include "screen_cursor.h"

#include "screen_common.h"
#include "screen_manager.h"
#include "styles.h"
#include "ui_metrics.h"
#include "ui/font_registry.h"

#ifdef EPASS_WALLPAPER_AUDIO
#include "attitude.h"
#include "epass_imu_cursor.h"
#include "imu_cal.h"
#include "sensor.h"
#endif

#include <math.h>
#include <stdio.h>
#include <string.h>

#define PAD_X 22
#define PAD_Y 132
#define PAD_W 316
#define PAD_H 326

static struct {
    lv_obj_t *dd_dir;
    lv_obj_t *dd_speed;
    lv_obj_t *status;
    lv_obj_t *cursor_h;
    lv_obj_t *cursor_v;
    lv_obj_t *cursor_dot;
    int pad_w;
    int pad_h;
#ifdef EPASS_WALLPAPER_AUDIO
    imu_sensor_t sensor;
    attitude_t att;
    epass_imu_cal_t cal;
    epass_imu_cursor_t cursor;
    bool imu_online;
    bool cal_dirty;
    uint32_t last_ms;
#endif
} self;

#ifdef EPASS_WALLPAPER_AUDIO
static void apply_cursor_cfg(bool keep_pos)
{
    epass_imu_cursor_config_t cfg;
    epass_imu_cursor_default_config(&cfg, self.pad_w, self.pad_h);
    epass_imu_cursor_apply_speed(&cfg.range_deg, &cfg.smooth_min_alpha,
                                 &cfg.smooth_max_alpha, self.cal.cursor_speed);
    cfg.idle_hide_ms = 0u; /* keep visible continuously during test */
    cfg.wake_dist_px = 0.0f;
    if (keep_pos && self.cursor.initialized)
        self.cursor.cfg = cfg;
    else
        epass_imu_cursor_init(&self.cursor, &cfg);
    epass_imu_cursor_set_enabled(&self.cursor, true);
    self.cursor.visible = true;
    self.cursor.state = IMU_CURSOR_ACTIVE;
    self.cursor.last_move_ms = lv_tick_get();
}

static void sync_crosshair(void)
{
    int cx = self.cursor.x;
    int cy = self.cursor.y;
    int arm = S(9);
    int thick = S(2) > 0 ? S(2) : 2;
    int gap = S(3);
    int pw = self.pad_w, ph = self.pad_h;
    if (cx < S(6)) cx = S(6);
    if (cx > pw - S(6)) cx = pw - S(6);
    if (cy < S(6)) cy = S(6);
    if (cy > ph - S(6)) cy = ph - S(6);

    if (self.cursor_h) {
        lv_obj_set_pos(self.cursor_h, cx - arm, cy - thick / 2);
        lv_obj_set_size(self.cursor_h, arm * 2, thick);
    }
    if (self.cursor_v) {
        lv_obj_set_pos(self.cursor_v, cx - thick / 2, cy - arm);
        lv_obj_set_size(self.cursor_v, thick, arm * 2);
    }
    if (self.cursor_dot) {
        int ds = gap + 1;
        lv_obj_set_pos(self.cursor_dot, cx - ds / 2, cy - ds / 2);
        lv_obj_set_size(self.cursor_dot, ds, ds);
    }
}

void screen_cursor_release(void)
{
#ifdef EPASS_WALLPAPER_AUDIO
    if (self.cal_dirty && self.cal.valid && !self.sensor.demo) {
        (void)epass_imu_cal_save(&self.cal);
        self.cal_dirty = false;
    }
    if (self.imu_online) {
        imu_sensor_close(&self.sensor);
        self.imu_online = false;
    }
#endif
}

static void on_delete(lv_event_t *e)
{
    (void)e;
    screen_cursor_release();
}

static void on_dir_changed(lv_event_t *e)
{
    uint32_t sel = lv_dropdown_get_selected(lv_event_get_target(e));
    self.cal.cursor_invert = (sel != 0u);
    (void)epass_imu_cal_save(&self.cal);
    if (self.imu_online && self.att.ready)
        attitude_recenter(&self.att);
    self.last_ms = 0;
    apply_cursor_cfg(false);
    sync_crosshair();
}

static void on_speed_changed(lv_event_t *e)
{
    uint32_t sel = lv_dropdown_get_selected(lv_event_get_target(e));
    if (sel >= EPASS_IMU_CURSOR_SPEED_COUNT)
        sel = EPASS_IMU_CURSOR_SPEED_DEFAULT;
    self.cal.cursor_speed = (uint8_t)sel;
    (void)epass_imu_cal_save(&self.cal);
    apply_cursor_cfg(true);
    sync_crosshair();
}

static void on_recenter(lv_event_t *e)
{
    (void)e;
    if (self.imu_online && self.att.ready)
        attitude_recenter(&self.att);
    self.last_ms = 0;
    apply_cursor_cfg(false);
    sync_crosshair();
}
#else
static void on_delete(lv_event_t *e) { (void)e; }
static void on_dir_changed(lv_event_t *e) { (void)e; }
static void on_speed_changed(lv_event_t *e) { (void)e; }
static void on_recenter(lv_event_t *e) { (void)e; }
#endif

static void on_back(lv_event_t *e)
{
    (void)e;
    screen_show(SCREEN_SETTINGS);
}

static lv_obj_t *make_bar(lv_obj_t *parent, lv_color_t color)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_style_bg_color(o, color, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

lv_obj_t *screen_cursor_create(void)
{
    memset(&self, 0, sizeof(self));
    lv_obj_t *root = ui_screen_root();
    lv_obj_add_event_cb(root, on_delete, LV_EVENT_DELETE, NULL);
    ui_header(root, "光标设置");

#ifdef EPASS_WALLPAPER_AUDIO
    (void)epass_imu_cal_load(&self.cal);
#endif

    lv_obj_t *t1 = lv_label_create(root);
    lv_obj_set_pos(t1, S(22), S(50));
    add_style_label_large(t1);
    lv_label_set_text(t1, "移动方向");

    self.dd_dir = lv_dropdown_create(root);
    lv_obj_set_pos(self.dd_dir, S(22), S(78));
    lv_obj_set_width(self.dd_dir, S(168));
    lv_dropdown_set_options(self.dd_dir, "哪边低往哪边\n反向");
    lv_obj_set_style_text_font(self.dd_dir, font_get(FONT_BODY, 14), LV_PART_MAIN | LV_STATE_DEFAULT);
#ifdef EPASS_WALLPAPER_AUDIO
    lv_dropdown_set_selected(self.dd_dir, self.cal.cursor_invert ? 1u : 0u);
#endif
    lv_obj_add_event_cb(self.dd_dir, on_dir_changed, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *t2 = lv_label_create(root);
    lv_obj_set_pos(t2, S(202), S(50));
    add_style_label_large(t2);
    lv_label_set_text(t2, "速率");

    self.dd_speed = lv_dropdown_create(root);
    lv_obj_set_pos(self.dd_speed, S(202), S(78));
    lv_obj_set_width(self.dd_speed, S(136));
    lv_dropdown_set_options(self.dd_speed, "慢速\n标准\n较快\n快速\n极快");
    lv_obj_set_style_text_font(self.dd_speed, font_get(FONT_BODY, 14), LV_PART_MAIN | LV_STATE_DEFAULT);
#ifdef EPASS_WALLPAPER_AUDIO
    if (self.cal.cursor_speed >= EPASS_IMU_CURSOR_SPEED_COUNT)
        self.cal.cursor_speed = EPASS_IMU_CURSOR_SPEED_DEFAULT;
    lv_dropdown_set_selected(self.dd_speed, self.cal.cursor_speed);
#endif
    lv_obj_add_event_cb(self.dd_speed, on_speed_changed, LV_EVENT_VALUE_CHANGED, NULL);

    /* Live crosshair test pad */
    int bw = S(2) > 0 ? S(2) : 2;
    self.pad_w = S(PAD_W) - 2 * bw;
    self.pad_h = S(PAD_H) - 2 * bw;
    lv_obj_t *pad = lv_obj_create(root);
    lv_obj_remove_style_all(pad);
    lv_obj_set_pos(pad, S(PAD_X), S(PAD_Y));
    lv_obj_set_size(pad, S(PAD_W), S(PAD_H));
    lv_obj_set_style_bg_color(pad, lv_color_hex(0x101a26), 0);
    lv_obj_set_style_bg_opa(pad, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(pad, lv_color_hex(0x3a5470), 0);
    lv_obj_set_style_border_width(pad, bw, 0);
    lv_obj_set_style_radius(pad, S(12), 0);
    lv_obj_remove_flag(pad, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    /* Subtle grid lines */
    lv_obj_t *gh = make_bar(pad, lv_color_hex(0x1f3042));
    lv_obj_set_pos(gh, S(16), self.pad_h / 2);
    lv_obj_set_size(gh, self.pad_w - S(32), 1);
    lv_obj_t *gv = make_bar(pad, lv_color_hex(0x1f3042));
    lv_obj_set_pos(gv, self.pad_w / 2, S(16));
    lv_obj_set_size(gv, 1, self.pad_h - S(32));

    /* Corner + center reference dots */
    const int inset = S(42);
    const int pts[][2] = {
        {self.pad_w / 2, self.pad_h / 2},
        {inset, inset}, {self.pad_w - inset, inset},
        {inset, self.pad_h - inset}, {self.pad_w - inset, self.pad_h - inset},
    };
    for (size_t i = 0; i < sizeof(pts) / sizeof(pts[0]); ++i) {
        lv_obj_t *dot = make_bar(pad, lv_color_hex(i == 0 ? 0x456688 : 0x2c4258));
        int d = S(i == 0 ? 8 : 6);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_size(dot, d, d);
        lv_obj_set_pos(dot, pts[i][0] - d / 2, pts[i][1] - d / 2);
    }

    self.cursor_h = make_bar(pad, lv_color_hex(0x58b4ff));
    self.cursor_v = make_bar(pad, lv_color_hex(0x58b4ff));
    self.cursor_dot = make_bar(pad, lv_color_hex(0xffffff));
    lv_obj_set_style_radius(self.cursor_dot, LV_RADIUS_CIRCLE, 0);

    self.status = lv_label_create(root);
    lv_obj_set_pos(self.status, S(22), S(468));
    lv_obj_set_width(self.status, S(316));
    add_style_label_small(self.status);
    lv_obj_set_style_text_align(self.status, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(self.status, "正在初始化传感器…");

    ui_text_button(root, 23, 513, 316, 52, UI_SEM_DEFAULT, "居中归零", on_recenter);
    ui_text_button(root, 23, 574, 316, 51, UI_SEM_DEFAULT, "返回", on_back);

#ifdef EPASS_WALLPAPER_AUDIO
    apply_cursor_cfg(false);
    sync_crosshair();
    if (imu_sensor_open(&self.sensor)) {
        self.imu_online = true;
        vec3_t a = {0, 0, 9.80665f}, g = {0};
        (void)imu_sensor_read(&self.sensor, &a, &g);
        attitude_init_with_bias(&self.att, self.cal.gyro_bias, sensor_to_board(a));
        attitude_recenter(&self.att);
        self.last_ms = 0;
        self.cal_dirty = false;
        lv_label_set_text(self.status, "倾斜设备体验光标方向与速率");
    } else {
        lv_label_set_text(self.status, "未检测到 IMU，设置仍已保存");
    }
#else
    lv_label_set_text(self.status, "当前构建未启用 IMU");
#endif
    return root;
}

void screen_cursor_tick(void)
{
#ifdef EPASS_WALLPAPER_AUDIO
    if (!self.imu_online)
        return;
    uint32_t now = lv_tick_get();
    if (self.last_ms != 0 && (uint32_t)(now - self.last_ms) < 10u)
        return;
    float dt = self.last_ms ? (float)(now - self.last_ms) * 0.001f : 0.016f;
    if (dt > 0.12f)
        dt = 0.02f;
    self.last_ms = now;

    vec3_t raw_a = {0}, raw_g = {0};
    if (!imu_sensor_read(&self.sensor, &raw_a, &raw_g))
        return;
    vec3_t ba = sensor_to_board(raw_a);
    vec3_t bg = sensor_to_board(raw_g);
    attitude_update(&self.att, ba, bg, dt);
    if (!self.att.ready)
        return;
    if (!self.sensor.demo && attitude_track_bias(&self.att, ba, bg, dt)) {
        self.cal.gyro_bias = self.att.bias;
        self.cal.valid = true;
        self.cal_dirty = true;
    }
    vec3_t ctilt = attitude_relative_cursor_deg(&self.att);
    epass_imu_cursor_apply_direction(&ctilt, self.cal.cursor_invert);
    float dps = sqrtf(bg.x * bg.x + bg.y * bg.y + bg.z * bg.z) * 57.29577951f;
    if (epass_imu_cursor_update(&self.cursor, ctilt.x, ctilt.y, dps, dt, now)) {
        sync_crosshair();
        char line[96];
        snprintf(line, sizeof(line), "速率: %s | 偏转: %+.0f° / %+.0f°",
                 epass_imu_cursor_speed_label(self.cal.cursor_speed),
                 ctilt.x, ctilt.y);
        lv_label_set_text(self.status, line);
    }
#endif
}
