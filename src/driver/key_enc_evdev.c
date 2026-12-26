#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <linux/input.h>
#include <errno.h>
#include <dirent.h>
#include <string.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <limits.h>
#include <time.h>

#include "utils/log.h"
#include "lvgl.h"
#include "driver/key_enc_evdev.h"

#define KEY_ENC_STALE_US 250000ULL
#define KEY_ENC_MAX_BACKLOG 6

// 加载/过渡动画期间置位:导航层通过 ui_hook_input_mute 打开。读回调看到后
// 抽干丢弃所有排队按键,而不是停止轮询——停轮询会让按下事件攒在内核 evdev
// 缓冲里,动画一结束一次性涌入连续误触发。
static volatile bool s_muted;
static uint64_t s_key0_down[KEY_ENC_EVDEV_MAX_FDS];
static bool s_key0_fired[KEY_ENC_EVDEV_MAX_FDS];

void key_enc_evdev_mute(bool muted){
    s_muted = muted;
}


static int key_enc_evdev_process_key(uint16_t code)
{
    switch(code) {
        case KEY_1:
            return LV_KEY_LEFT;
        case KEY_2:
            return LV_KEY_RIGHT;
        case KEY_3:
            return LV_KEY_ENTER;
        case KEY_4:
            return LV_KEY_ESC;
        case KEY_0:
            return LV_KEY_END;
        default:
            return 0;
    }
}

void print_lv_key_str(int key){
    switch(key){
        case LV_KEY_LEFT:
            log_debug("LV_KEY_LEFT");
            break;
        case LV_KEY_RIGHT:
            log_debug("LV_KEY_RIGHT");
            break;
        case LV_KEY_ENTER:
            log_debug("LV_KEY_ENTER");
            break;
        case LV_KEY_ESC:
            log_debug("LV_KEY_ESC");
            break;
        case LV_KEY_END:
            log_debug("LV_KEY_END");
            break;
        default:
            log_debug("unknown key: %d", key);
    }
}

static int key_bit_test(const unsigned long *bits, int bit)
{
    return !!(bits[bit / (sizeof(unsigned long) * 8)] &
              (1UL << (bit % (sizeof(unsigned long) * 8))));
}

/* 设备是否具备我们关心的数字键（过滤触摸屏等纯 BTN_* 设备） */
static int key_enc_evdev_has_nav_keys(int fd)
{
    unsigned long key_bits[(KEY_MAX + 1 + (sizeof(unsigned long) * 8) - 1) /
                           (sizeof(unsigned long) * 8)];
    memset(key_bits, 0, sizeof(key_bits));
    if(ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits) < 0) {
        return 0;
    }
    return key_bit_test(key_bits, KEY_0) ||
           key_bit_test(key_bits, KEY_1) ||
           key_bit_test(key_bits, KEY_2) ||
           key_bit_test(key_bits, KEY_3) ||
           key_bit_test(key_bits, KEY_4);
}

static int key_enc_evdev_open_one(const char *path, int require_nav_keys, bool *is_mono)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if(fd < 0) {
        log_warn("Failed to open evdev %s: %s", path, strerror(errno));
        return -1;
    }
    if(require_nav_keys && !key_enc_evdev_has_nav_keys(fd)) {
        close(fd);
        return -1;
    }

    bool mono = false;
#ifdef EVIOCSCLOCKID
    int clkid = CLOCK_MONOTONIC;
    if(ioctl(fd, EVIOCSCLOCKID, &clkid) == 0) {
        mono = true;
    }
#endif
    /* 丢弃打开前已在内核队列里的残留事件（例如刚从子应用退出时的松手） */
    struct input_event stale;
    while(read(fd, &stale, sizeof(stale)) > 0) {}

    if(is_mono) *is_mono = mono;
    log_info("Opened key evdev: %s (fd=%d, mono=%d)", path, fd, mono ? 1 : 0);
    return fd;
}

static void key_enc_evdev_add_fd(key_enc_evdev_t *ctx, int fd, bool mono)
{
    if(fd < 0) {
        return;
    }
    if(ctx->evdev_fd_count >= KEY_ENC_EVDEV_MAX_FDS) {
        log_warn("Too many evdev devices (max %d), skipping fd %d",
                 KEY_ENC_EVDEV_MAX_FDS, fd);
        close(fd);
        return;
    }
    int idx = ctx->evdev_fd_count++;
    ctx->evdev_fds[idx] = fd;
    ctx->evdev_mono[idx] = mono;
}

static void key_enc_evdev_scan_all(key_enc_evdev_t *ctx)
{
    DIR *dir = opendir("/dev/input");
    if(!dir) {
        log_error("Failed to open /dev/input: %s", strerror(errno));
        return;
    }

    struct dirent *ent;
    while((ent = readdir(dir)) != NULL) {
        /* 只认 eventN，跳过 mice / js* 等 */
        if(strncmp(ent->d_name, "event", 5) != 0) {
            continue;
        }
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);
        bool mono = false;
        int fd = key_enc_evdev_open_one(path, 1, &mono);
        key_enc_evdev_add_fd(ctx, fd, mono);
    }
    closedir(dir);

    log_info("key_enc_evdev: scanned %d event device(s) with nav keys",
             ctx->evdev_fd_count);
}

static uint64_t mono_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000ULL);
}

static void queue_clear(key_enc_evdev_t *ctx)
{
    ctx->q_head = 0;
    ctx->q_tail = 0;
    ctx->q_count = 0;
}

static void queue_push(key_enc_evdev_t *ctx, uint32_t key, bool pressed)
{
    if(ctx->q_count >= KEY_ENC_QUEUE_CAP || ctx->q_count >= KEY_ENC_MAX_BACKLOG) {
        /* 丢弃最老的未消费事件，防止卡顿后大段回放旧按键 */
        ctx->q_head = (uint8_t)((ctx->q_head + 1u) % KEY_ENC_QUEUE_CAP);
        ctx->q_count--;
    }
    ctx->queue[ctx->q_tail] = (key_enc_event_t){ .key = key, .pressed = pressed };
    ctx->q_tail = (uint8_t)((ctx->q_tail + 1u) % KEY_ENC_QUEUE_CAP);
    ctx->q_count++;
}

static bool queue_pop(key_enc_evdev_t *ctx, key_enc_event_t *out)
{
    if(ctx->q_count == 0) {
        return false;
    }
    *out = ctx->queue[ctx->q_head];
    ctx->q_head = (uint8_t)((ctx->q_head + 1u) % KEY_ENC_QUEUE_CAP);
    ctx->q_count--;
    return true;
}

static void drain_fds_to_queue(key_enc_evdev_t *ctx)
{
    struct input_event in;
    uint64_t now = mono_now_us();

    for(int i = 0; i < ctx->evdev_fd_count; i++) {
        int fd = ctx->evdev_fds[i];
        bool mono = ctx->evdev_mono[i];
        while(read(fd, &in, sizeof(in)) == sizeof(in)) {
            if(in.type != EV_KEY || in.value == 2) {
                continue;
            }
            /* Short KEY_0 is owned by passport-screen. A held key on the
             * desktop opens the shutdown confirmation at 0.8s while still held. */
            if (in.code == KEY_0) {
                if (in.value == 1) {
                    s_key0_down[i] = now;
                    s_key0_fired[i] = false;
                } else {
                    s_key0_down[i] = 0;
                    s_key0_fired[i] = false;
                }
                continue;
            }
            int key = key_enc_evdev_process_key(in.code);
            if(key == 0) {
                continue;
            }
            if(mono && in.value == 1) {
                uint64_t ev_us = (uint64_t)in.input_event_sec * 1000000ULL +
                                 (uint64_t)in.input_event_usec;
                if(now > ev_us && (now - ev_us) > KEY_ENC_STALE_US) {
                    /* 丢弃超过 250ms 的积压按键，只保留实时点击 */
                    continue;
                }
            }
            queue_push(ctx, (uint32_t)key, in.value != 0);
        }
        if (s_key0_down[i] && !s_key0_fired[i] &&
            now >= s_key0_down[i] + 800000ULL &&
            now - s_key0_down[i] < 10000000ULL) {
            s_key0_fired[i] = true;
            int power = open("/sys/class/backlight/backlight/bl_power", O_RDONLY);
            char state = 0;
            if (power >= 0) {
                if (read(power, &state, 1) != 1) state = 0;
                close(power);
            }
            if (state == '0') {
                queue_push(ctx, LV_KEY_END, true);
                queue_push(ctx, LV_KEY_END, false);
            }
        }
    }
}

// 官方文档中说只需要在key_pressed的时候回传data->key
// 实际上松开的事件也需要回传，否则默认的事件是“放开了enter按钮”，导致误触发选择。
// 此外 evdev只会在按钮按下/松开的时候产生数据（被read），因此需要缓存数据。
static void key_enc_evdev_read_cb(lv_indev_t * indev, lv_indev_data_t * data){

    static int last_key = 0;
    static int last_state = LV_INDEV_STATE_RELEASED;

    key_enc_evdev_t * key_enc_evdev = (key_enc_evdev_t *)lv_indev_get_driver_data(indev);
    struct input_event in = { 0 };

    if(s_muted){
        /* 抽干各 fd 的排队事件后丢弃,并复位到 RELEASED,解禁后从干净态起步 */
        for(int i = 0; i < key_enc_evdev->evdev_fd_count; i++) {
            while(read(key_enc_evdev->evdev_fds[i], &in, sizeof(in)) > 0){ /* drain */ }
        }
        queue_clear(key_enc_evdev);
        memset(s_key0_down, 0, sizeof(s_key0_down));
        memset(s_key0_fired, 0, sizeof(s_key0_fired));
        last_key = 0;
        last_state = LV_INDEV_STATE_RELEASED;
        data->key = 0;
        data->state = LV_INDEV_STATE_RELEASED;
        data->continue_reading = false;
        return;
    }

    drain_fds_to_queue(key_enc_evdev);

    key_enc_event_t ev;
    if(queue_pop(key_enc_evdev, &ev)) {
        if(ev.pressed) {
            data->key = ev.key;
            data->state = LV_INDEV_STATE_PRESSED;
            last_key = (int)ev.key;
            last_state = LV_INDEV_STATE_PRESSED;
            if(key_enc_evdev->input_cb) {
                key_enc_evdev->input_cb(data->key);
            }
        } else {
            data->state = LV_INDEV_STATE_RELEASED;
            data->key = last_key ? last_key : (int)ev.key;
            last_state = LV_INDEV_STATE_RELEASED;
        }
        data->continue_reading = (key_enc_evdev->q_count > 0 && !s_muted);
        return;
    }

    data->key = last_key;
    data->state = last_state;
    data->continue_reading = false;
}

lv_indev_t * key_enc_evdev_init(key_enc_evdev_t * key_enc_evdev){
    lv_indev_t * indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_ENCODER);
    lv_indev_set_read_cb(indev, key_enc_evdev_read_cb);
    key_enc_evdev->indev = indev;
    key_enc_evdev->evdev_fd_count = 0;
    queue_clear(key_enc_evdev);
    lv_indev_set_driver_data(indev, key_enc_evdev);

    if(key_enc_evdev->dev_path[0] != '\0') {
        /* 指定路径：不要求 ioctl 过滤（兼容旧用法） */
        bool mono = false;
        int fd = key_enc_evdev_open_one(key_enc_evdev->dev_path, 0, &mono);
        if(fd < 0) {
            log_error("Failed to open evdev file: %s", key_enc_evdev->dev_path);
            return NULL;
        }
        key_enc_evdev_add_fd(key_enc_evdev, fd, mono);
    } else {
        key_enc_evdev_scan_all(key_enc_evdev);
        if(key_enc_evdev->evdev_fd_count == 0) {
            log_error("No /dev/input/event* with nav keys found");
            return NULL;
        }
    }

    return indev;
}

void key_enc_evdev_destroy(key_enc_evdev_t * key_enc_evdev){
    for(int i = 0; i < key_enc_evdev->evdev_fd_count; i++) {
        if(key_enc_evdev->evdev_fds[i] >= 0) {
            close(key_enc_evdev->evdev_fds[i]);
            key_enc_evdev->evdev_fds[i] = -1;
        }
    }
    key_enc_evdev->evdev_fd_count = 0;
    queue_clear(key_enc_evdev);
    lv_indev_delete(key_enc_evdev->indev);
}
