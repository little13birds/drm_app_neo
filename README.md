![app_banner](./docs/assets/drm_app_banner.png)

# 电子通行证播放器程序（ArkEPass-Rev 启动器）

> **分支约定（ArkEPass-Rev）**
> - 本仓默认分支为 **`arkepass-rev`**，直接基于官方 `a3.0-rc2` 实际使用的上游提交 **`da86dac`**（比上游 `main @ 64d3bf9` 早 4 个提交），以单一干净分支**彻底取代旧版 `17` 个 `prts-*.patch`**。
> - 作者原版无修改代码完整保留在 **`main`** 分支（fork 自 [rhodesepass/drm_app_neo](https://github.com/rhodesepass/drm_app_neo)）。
> - 配套主控仓与内置应用见 [little13birds/ArkEPass-Rev](https://github.com/little13birds/ArkEPass-Rev) 与 [little13birds/epass-applications](https://github.com/little13birds/epass-applications)。

### 相比上游 `da86dac` 的主要改动

- 桌面壁纸：视差网格渲染（`wallpaper_grid.{c,h}`）、动态视频壁纸音频联动、壁纸管理入口与大容量 MP4 demux 修复
- 光标与设置：`screen_cursor.{c,h}` 独立 IMU 光标设置与预览页面、离开页面释放光标、设置页开关状态同步
- 应用与系统：内置应用顺序/扫描/引号路径启动修复、设备信息精简、主菜单底部显示真实 Git 提交号（`v0.6_<sha>`）、`SD_DEV_PATH_SD_BOOT` 修正为 `/dev/mmcblk0p4`、`is_sd_mounted()` 与 `total == 0` 保护；`font_registry.c` 在接入 `apps/` 构建时复用公共 `epass_font.h` 双路径字体解析（`/sd/resources/fonts/` → `/usr/share/fonts/epass/`）

### ArkEPass-Rev 交叉编译参数

推荐通过主控仓 `python scripts/passport.py build --rev rev1 --pull` 自动编译 `app_360` / `app_720`；手动配置时需额外传入：

```bash
cmake -S . -B build-launcher-arm \
  -DCMAKE_TOOLCHAIN_FILE="$HOST/share/buildroot/toolchainfile.cmake" \
  -DCMAKE_BUILD_TYPE=Release \
  -DPASSPORT_AUDIO_APP_SOURCE="<epass-applications>/applications" \
  -DPASSPORT_FAAD_BUILD="<build-apps-arm>/applications/sonix_music/vendor/faad2" \
  -DEPASS_OVERRIDE_TAG="v0.6" \
  -DEPASS_OVERRIDE_COMMIT="$(git rev-parse --short HEAD)"
cmake --build build-launcher-arm --target app_360 app_720 -j
```

---

## 原版说明（Rhodes E-Pass）

基于DRM、LVGL和一点寄存器魔法的“方舟通行证”展示程序

```mermaid
graph TD
    %% ===== Top -> Bottom blend order: 2 / 1 / 0 =====
    
    subgraph MGMT["Managements"]
        PRTS["PRTS 调度/定时器<br/>src/prts/*"]
        APP["拓展APP/IPC<br/>src/apps/*"]
        
        APP --> PRTS
    end

    subgraph L2["Layer 2 / UI (RGB565) - Top"]
        LVGL["LVGL 渲染与线程<br/>src/render/lvgl_drm_warp.c"]
        EEZ["EEZ Studio 生成 UI<br/> eeZ_design/src/ui/*"]
        ACTIONS["业务回调/逻辑<br/>src/ui/actions_*.c<br/>src/ui/scr_transition.c 等"]
        EEZ --> LVGL
        ACTIONS --> LVGL
    end

    subgraph L1["Layer 1 / Overlay - Middle"]
        OVERLAY["Overlay 绘制<br/>transitions/opinfo<br/>src/overlay/*"]
        
        PRTS --> OVERLAY
    end

    subgraph L0["Layer 0 / Video - Bottom"]
        MP["Mediaplayer (Cedar 解码)<br/>src/render/mediaplayer.c"]
        PRTS --> MP
    end

    subgraph DW["Driver: drm_warpper + custom ioctl"]
        Q["display_queue/free_queue + display thread<br/>等待 vblank -> ioctl commit"]
        IOCTL["DRM_IOCTL_SRGN_ATOMIC_COMMIT<br/>挂载 FB / 设置坐标 / 设置 alpha"]
        DEBE["sun4i DEBE<br/>Plane Blend: 2/1/0"]
        Q --> IOCTL --> DEBE
    end
    
    subgraph UTILS["Utils"]
        LOG["日志"]
        BQ["队列"]
        T["定时器"]
        MISC["....."]
    end

    LVGL -->|"enqueue NORMAL FB"| Q
    OVERLAY -->|"enqueue NORMAL FB"| Q
    MP -->|"enqueue YUV FB"| Q
```

## 开始使用

播放程序与电子通行证固件一起分发，可在[https://github.com/rhodesepass/buildroot/releases](https://github.com/rhodesepass/buildroot/releases)下载最新固件。

## 编译方法

### 直接编译

需要提前准备的其他源码：

* 本项目的buildroot https://github.com/rhodesepass/buildroot

构建:

1. 拉取上文提到的buildroot,按repo中readme编译一次 编译工具链及依赖库
2. 运行source ./output/host/environment-setup 将生成的工具链和依赖设置为默认工具链和依赖
3. 在本repo目录下:
```bash
mkdir build
cd build
cmake .. # 以release模式编译，或
cmake -DCMAKE_BUILD_TYPE=Debug .. # 以debug模式编译
make
```

若正常则终端显示此日志且build目录中出现epass_drm_app二进制文件

```
[100%] Built target epass_drm_app
```

### 跟随buildroot一起生成

直接拉取上文提到的buildroot,按repo中readme编译一次，生成的镜像里就有了。编译目录在output/build/epass_drm_app-xxxxx/下

## 开发指引

* [程序结构](docs/application_structure.md)
* [overlay层开发指南](docs/overlay_dev_note.md)

## 直接嵌入的开源代码

* [log](https://github.com/rxi/log.c) A minimal but powerful logging facility for C.
* [stb](https://github.com/nothings/stb) single-file public domain libraries for C/C++
* [code128](https://github.com/fhunleth/code128) barcode generator
* [lvgl](https://github.com/lvgl/lvgl) Embedded graphics library to create beautiful UIs for any MCU, MPU and display type.
* [cJSON](https://github.com/DaveGamble/cJSON) Ultralightweight JSON parser in ANSI C