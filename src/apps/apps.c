#include "apps.h"
#ifdef EPASS_WALLPAPER_AUDIO
#include "wp_session.h"
#endif
#include "utils/log.h"
#include "utils/timer.h"
#include "utils/compat.h"
#include <apps/apps_cfg_parse.h>
#include <apps/extmap.h>
#include <config.h>
#include <errno.h>
#include <stdlib.h>
#include <ui_screens/ui_services.h>
#include <utils/misc.h>
#include "apps/ipc_common.h"
// 进程启动/IPC 是纯 POSIX 子系统；Windows(PC 交叉编译)下整体 stub，见下方
// #ifdef _WIN32 分支。这两块只在设备侧重要。
#ifndef _WIN32
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include "apps/ipc_server.h"
#endif

static void apps_bg_app_check_timer_cb(void *userdata, bool is_last) {
    apps_t *apps = (apps_t *)userdata;
#ifndef _WIN32
    for (int i = 0; i < apps->app_count; i++) {
        if (apps->apps[i].type == APP_TYPE_BACKGROUND) {
        if (apps->apps[i].pid != -1) {
            // if pid still alive
            if (kill(apps->apps[i].pid, 0) == 0) {
            continue;
            } else {
            // pid is not alive
            apps->apps[i].pid = -1;
            }
        }
        }
    }
#else
    (void)apps; // Windows 无后台进程，pid 恒 -1
#endif
}

/* Put built-in tools first without changing the relative order of other apps.
 * Called before exposing either a fresh scan or a hotplug rescan to the UI. */
static void prioritize_passport_apps(apps_t *apps)
{
    static const char *const order[] = {
        "01fdbddb-4d5d-40af-b9c4-d5d3616a6d0a", /* sonix_music */
        "5794ae54-c5b6-4d78-8cdd-6cb5fa4f48d2", /* video_player */
        "082fa930-f612-48b1-8d17-5202e14683fb", /* recorder */
        "82b8eb41-b7be-44a8-8053-b2620c0be61d", /* ebook_reader */
        "10b1ab0d-1c30-4f95-99dc-f9ca9df7f6ad", /* image_viewer */
        "8feaf676-8957-4c23-87d0-a097b9b92f11", /* emulator */
        "3741b07c-f724-46d9-807f-6103c19d2754", /* imu_cube */
        "7b9a43d2-6b2f-4e8d-9d40-2f89f1c3a501", /* wallpaper_3d */
    };
    int next = 0;
    for (unsigned n = 0; n < sizeof(order)/sizeof(order[0]); ++n) {
        uuid_t uuid;
        if (uuid_parse(order[n], &uuid) != 0)
            continue;
        for (int i = next; i < apps->app_count; ++i) {
            app_entry_t *entry = &apps->apps[i];
            if (entry->source != APP_SOURCE_NAND || !uuid_compare(&entry->uuid, &uuid))
                continue;
            app_entry_t tmp = *entry;
            memmove(&apps->apps[next+1], &apps->apps[next], (i-next)*sizeof(tmp));
            apps->apps[next++] = tmp;
            break;
        }
    }

    /* Extension handlers point to the old slots. Rebind before renumbering. */
    app_entry_t *by_old_index[APPS_MAX];
    for (int i = 0; i < apps->app_count; ++i)
        by_old_index[apps->apps[i].index] = &apps->apps[i];
    for (int i = 0; i < apps->extmap.extmap_count; ++i) {
        apps_extmap_entry_t *e = &apps->extmap.extmap[i];
        if (e->app) {
            int slot = (int)(e->app - apps->apps);
            if (slot >= 0 && slot < apps->app_count)
                e->app = by_old_index[slot];
        }
    }
    for (int i = 0; i < apps->app_count; ++i)
        apps->apps[i].index = i;
}

int apps_init(apps_t *apps, prts_t *prts) {
    log_info("==> Apps Initializing...");
    apps->app_count = 0;
    apps->prts = prts;

    apps->parse_log_f = fopen(APPS_PARSE_LOG, "w");
    if (apps->parse_log_f == NULL) {
        log_error("failed to open parse log file: %s", APPS_PARSE_LOG);
    }

    // SD 热插拔:无条件两边都扫,目录打不开时 apps_cfg_scan 返回 0 是安全空操作。
    int errcnt = apps_cfg_scan(apps, APPS_DIR, APP_SOURCE_NAND);
    errcnt += apps_cfg_scan(apps, APPS_DIR_SD, APP_SOURCE_SD);
    prioritize_passport_apps(apps);

    if (errcnt != 0) {
        log_warn("failed to load apps, error count: %d", errcnt);
        ui_warning(UI_WARNING_APP_LOAD_ERROR);
    }

#ifndef APP_RELEASE
    for (int i = 0; i < apps->app_count; i++) {
        apps_cfg_log_entry(&apps->apps[i]);
    }
    apps_extmap_log_entry(&apps->extmap);
#endif // APP_RELEASE

    prts_timer_create(&apps->bg_app_check_timer, 0, APPS_BG_APP_CHECK_PERIOD, -1,
                        apps_bg_app_check_timer_cb, apps);

#ifndef _WIN32
    atomic_store(&apps->ipc_running, 1);
    pthread_create(&apps->ipc_thread, NULL, apps_ipc_server_thread, apps);
#endif

    log_info("==> Apps Initalized! %d apps loaded", apps->app_count);
    return 0;
}

int apps_reload(apps_t *apps) {
    // 重扫会重建整个 apps[] 数组,运行中的后台应用 pid 会被清掉,导致
    // bg_app_check_timer 追踪不到、退出时无法 kill。先按 uuid 快照旧 pid,重扫后回填。
    struct { uuid_t uuid; int pid; } bg_snapshot[APPS_MAX];
    int bg_count = 0;
    for (int i = 0; i < apps->app_count; i++) {
        if (apps->apps[i].type == APP_TYPE_BACKGROUND && apps->apps[i].pid != -1) {
            bg_snapshot[bg_count].uuid = apps->apps[i].uuid;
            bg_snapshot[bg_count].pid = apps->apps[i].pid;
            bg_count++;
        }
    }

    // extmap 存的是指向 apps[] 的裸指针,重扫前必须先清掉,否则悬空。
    apps_extmap_init(&apps->extmap);
    apps->app_count = 0;

    // SD 是热插拔的,启动时的 use_sd 快照会过期,重扫时无条件两边都找。
    // 目录打不开(SD 未插/已拔)时 apps_cfg_scan 返回 0,是安全的空操作。
    int errcnt = apps_cfg_scan(apps, APPS_DIR, APP_SOURCE_NAND);
    errcnt += apps_cfg_scan(apps, APPS_DIR_SD, APP_SOURCE_SD);
    prioritize_passport_apps(apps);

    for (int i = 0; i < apps->app_count; i++) {
        if (apps->apps[i].type != APP_TYPE_BACKGROUND)
            continue;
        for (int j = 0; j < bg_count; j++) {
            if (uuid_compare(&apps->apps[i].uuid, &bg_snapshot[j].uuid)) {
                apps->apps[i].pid = bg_snapshot[j].pid;
                break;
            }
        }
    }

    if (errcnt != 0) {
        log_warn("apps_reload: failed to load apps, error count: %d", errcnt);
        ui_warning(UI_WARNING_APP_LOAD_ERROR);
    }

#ifndef APP_RELEASE
    for (int i = 0; i < apps->app_count; i++) {
        apps_cfg_log_entry(&apps->apps[i]);
    }
    apps_extmap_log_entry(&apps->extmap);
#endif

    log_info("==> Apps reloaded! %d apps loaded", apps->app_count);
    return errcnt;
}

static int kill_app_background(int pgid);

int apps_destroy(apps_t *apps) {
    prts_timer_cancel(apps->bg_app_check_timer);

#ifndef _WIN32
    //kill all background apps
    for (int i = 0; i < apps->app_count; i++) {
        if (apps->apps[i].type == APP_TYPE_BACKGROUND && apps->apps[i].pid != -1) {
            kill_app_background(apps->apps[i].pid);
        }
    }
    pid_t pid;
    int status;
    usleep(1 * 1000 * 1000);

    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        if (WIFEXITED(status)) {
            log_info("destory:child process %d exited with status %d", pid, WEXITSTATUS(status));
        }
    }

    atomic_store(&apps->ipc_running, 0);
    pthread_join(apps->ipc_thread, NULL);
#endif
    if (apps->parse_log_f)
        fclose(apps->parse_log_f);
    return 0;
}

extern int g_exitcode;
extern int g_running;

#ifndef _WIN32
/* One shell word, safe for app directories and book/video paths with spaces. */
static void write_shell_quoted(FILE *fp, const char *text) {
    fputc('\'', fp);
    for (const unsigned char *p = (const unsigned char *)text; p && *p; ++p) {
        if (*p == '\'')
            fputs("'\\''", fp);
        else
            fputc(*p, fp);
    }
    fputc('\'', fp);
}

static int launch_app_foreground(const char *basename, const char *working_dir,
                                 const char *args) {
    if (!basename || !working_dir)
        return -1;

    char exec[128];
    join_path(exec, sizeof(exec), working_dir, basename);
    if (!file_exists_readable(exec)) {
        log_error("executable file not found: %s", exec);
        return -1;
    }

    FILE *fp = fopen("/tmp/appstart", "w");
    if (!fp) {
        log_error("unable to write to /tmp/appstart???: %s", strerror(errno));
        return -1;
    }

    fputs("#!/bin/sh\n", fp);
    fputs("chmod +x ", fp);
    write_shell_quoted(fp, exec);
    fputc('\n', fp);
    fputs("cd ", fp);
    write_shell_quoted(fp, working_dir);
    fputc('\n', fp);
    write_shell_quoted(fp, exec);
    if (args && args[0] != '\0') {
        fputc(' ', fp);
        write_shell_quoted(fp, args);
    }
    fputc('\n', fp);

    fflush(fp);
    fsync(fileno(fp));
    fclose(fp);

    log_info("/tmp/appstart written: %s %s %s", exec, working_dir, args);
    g_exitcode = EXITCODE_APPSTART;
    g_running = 0;
    return 0;
}

// return pid/pgid if success, -1 if failed
static int launch_app_background(const char *basename, const char *working_dir,
                                 const char *arg_path) // 单个参数：文件路径
{
    if (!basename || !working_dir)
        return -1;

    char exec_path[128];
    join_path(exec_path, sizeof(exec_path), working_dir, basename);
    if (!file_exists_readable(exec_path))
        return -1;

    pid_t pid = fork();
    if (pid < 0)
        return -1;

    if (pid == 0) {
        if (setpgid(0, 0) != 0)
            _exit(127);

        if (chdir(working_dir) != 0)
            _exit(127);

        if (arg_path && arg_path[0] != '\0')
            execl(exec_path, basename, arg_path, (char *)NULL);
        else
            execl(exec_path, basename, (char *)NULL);

        _exit(127);
    }

    (void)setpgid(pid, pid);

    log_info("launched app background: %s,pid: %d", exec_path, pid);
    return pid; // 这个 pid，同时它也是 pgid
}

static int kill_app_background(int pgid) {
    if (pgid <= 0)
        return -1;

    // 先温和退出
    kill(-pgid, SIGTERM);

    const int step_us = 50000;
    for (int waited = 0; waited < APPS_BG_KILL_TIMEOUT_US; waited += step_us) {
        if (kill(-pgid, 0) == -1 && errno == ESRCH)
            return 0; // 组里已无人
        usleep(step_us);
    }

    log_warn("app background %d did not exit, killing it forcefully", pgid);
    // 还没退出就强杀
    kill(-pgid, SIGKILL);
    return 0;
}
#else // _WIN32：fork/exec/kill 无等价，进程启动整套 stub（仅设备侧需要）
static int launch_app_foreground(const char *basename, const char *working_dir,
                                 const char *args) {
    (void)basename; (void)working_dir; (void)args;
    log_warn("app launch not supported on this platform (Windows)");
    return -1;
}
static int launch_app_background(const char *basename, const char *working_dir,
                                 const char *arg_path) {
    (void)basename; (void)working_dir; (void)arg_path;
    log_warn("app launch not supported on this platform (Windows)");
    return -1;
}
static int kill_app_background(int pgid) {
    (void)pgid;
    return -1;
}
#endif // _WIN32

int apps_try_launch_by_file(apps_t *apps, const char *working_dir,
                            const char *basename) {
    if (!working_dir || !basename)
        return -1;

    char ext[10];
    // 提取文件扩展名
    const char *dot = strrchr(basename, '.');
    if (dot && *(dot + 1) != '\0') {
        strncpy(ext, dot, sizeof(ext) - 1);
        ext[sizeof(ext) - 1] = '\0';
    } else {
        ext[0] = '\0';
    }

    if (ext[0] == '\0') {
        log_info("no extension found, launch app foreground: %s", basename);
        return launch_app_foreground(basename, working_dir, NULL);
    }

    app_entry_t *app = NULL;
    apps_extmap_get(&apps->extmap, ext, &app);
    if (!app) {
        log_info("no extension found, launch app foreground: %s", basename);
        return launch_app_foreground(basename, working_dir, NULL);
    }

    const char *app_basename = path_basename(app->executable_path);
    if (!app_basename) {
        log_error("unable to get basename of %s", app->executable_path);
        return -1;
    }
    char file_full_path[128];
    join_path(file_full_path, sizeof(file_full_path), working_dir, basename);
    if (!file_exists_readable(file_full_path)) {
        log_error("file not found: %s", file_full_path);
        return -1;
    }

    if (app->type == APP_TYPE_BACKGROUND) {
        log_info("launch app foreground: %s,file: %s", app->executable_path,
                file_full_path);

        if(app->pid != -1){
            ui_warning(UI_WARNING_APP_ALREADY_RUNNING);
            return -1;
        }
        
        int pid = launch_app_background(app_basename, app->app_dir, file_full_path);
        if (pid > 0) {
            app->pid = pid;
            return 0;
        } 
        else {
            log_error("failed to launch app background: %s", app->executable_path);
            return -1;
        }
    }
    log_info("launch app foreground: %s,file: %s", app->executable_path,
            file_full_path);
    return launch_app_foreground(app_basename, app->app_dir, file_full_path);
}

int apps_try_launch_by_index(apps_t *apps, int index) {
    if (index < 0 || index >= apps->app_count)
        return -1;
    app_entry_t *app = &apps->apps[index];
    if (app->type == APP_TYPE_FOREGROUND_EXTENSION_ONLY) {
        return -1;
    } else if (app->type == APP_TYPE_FOREGROUND) {
#ifdef EPASS_WALLPAPER_AUDIO
        wp_id_t id;
        uuid_format(&app->uuid,id);
        if (app->source == APP_SOURCE_NAND && !strcmp(id,WP_MANAGER_UUID)) {
            if (!prts_prepare_wallpaper_manager(apps->prts)) return -1;
            int rc = launch_app_foreground(app->executable_path,app->app_dir,NULL);
            if (rc) wp_session_clear();
            return rc;
        }
#endif
        return launch_app_foreground(app->executable_path, app->app_dir, NULL);
    }
    return -1;
}

int apps_toggle_bg_app_by_index(apps_t *apps, int index) {
    if (index < 0 || index >= apps->app_count)
        return -1;
    app_entry_t *app = &apps->apps[index];
    if (app->type != APP_TYPE_BACKGROUND)
        return -1;
    if (app->pid == -1) {
        int pid = launch_app_background(app->executable_path, app->app_dir, NULL);
        if (pid > 0) {
            app->pid = pid;
            return 0;
        } else {
            log_error("failed to launch app background: %s", app->executable_path);
            return -1;
        }
    } else {
        return kill_app_background(app->pid);
    }
}