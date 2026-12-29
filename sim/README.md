# AtomCam Linux 模拟器

`app/` 由模拟器和 BK7258 固件共同编译。Home、状态栏和应用入口只有一份；显示、事件循环和设备服务分别位于 `sim/` 和 `embed/ap/`。移植来源为本机 `lv_port_linux` 的 `8f9a14f426998e3fb67b8cdb4eba2e6e2d12acae`，原许可证见 [`app/LICENSE`](../app/LICENSE)。模拟器使用 SDL2，不需要原工程的 Wayland 协议生成工具。

## 编译与运行

需要 Linux、CMake ≥ 3.18、C/C++ 编译器、Git、SDL2、libjpeg-turbo、libpng 和 FreeType（Debian/Ubuntu：`libfreetype-dev`）的开发包。首次配置默认通过 Git 下载固定版本的 LVGL（与源模拟器相同的 9.6-dev 提交）。如已有该版本源码，可离线配置：

```sh
cmake -S sim -B sim/build \
  -DFETCHCONTENT_SOURCE_DIR_LVGL=/path/to/lvgl
cmake --build sim/build -j
ctest --test-dir sim/build --output-on-failure

sim/build/lvglsim               # 完整模拟器，默认 320×240 横屏
sim/build/lvglsim --font-bench  # 比较内置、ACF 和 FreeType；需准备两份外置字库
sim/build/lvglsim --lcd-only    # 横屏 LCD-only Home，不启用设备按键
sim/build/lvglsim -W 240 -H 320 # 可选竖屏预览
```

[外置字体安装及 benchmark 说明](../tools/fonts/README.md)。如有 DejaVuSans，CTest 还会测试 FreeType 字形与缓存；其他环境可配置 `-DATOMCAM_TEST_TTF=/path/to/font.ttf`（需包含 Ω，且 U+00A1 至 U+04FF 至少有 257 个字形用于 LRU 淘汰测试）。

在线构建时去掉 `-DFETCHCONTENT_SOURCE_DIR_LVGL=...`。测试通过 SDL dummy 驱动检查两个模式都能绘制非空 Home 帧，且完整模式能用按键进入 Settings 后返回。LCD-only 测试故意使用不可用的模拟存储。

完整模式用方向键或 WASD 移动焦点，Enter 确认，Space 为快门/返回。模拟磁盘 `.int_disk/`、`.ext_disk/` 建在运行目录下；图库和播放器可读其中的 `photo/` 和 `music/`。实况预览需要 V4L2 摄像头（默认 `/dev/video0`，可设 `BSP_CAMERA_DEVICE`）；录制和媒体播放另需 `ffmpeg`、`ffprobe`、`ffplay` 以及相应音频设备。无摄像头也可浏览 Home 和其他页面。LCD-only 不初始化上述服务，也不响应应用按键。

相机中按上键开关 PEAK 红线和清晰度曲线，左右调 LOW/MID/HIGH，下键进入 5x，方向键移动、Enter 回中，长按下键一秒退出。模拟器按 V4L2 实际尺寸裁剪五分之一宽高，再适配窗口；1600×1200 输入配默认窗口时为原像素。测试 `focus_assist` 不需要摄像头。

固件使用 BK SDK 自带的 LVGL 9.3，详见 [`embed/README.md`](../embed/README.md)。公共 Home 只使用两个版本共有的公开 API；完整媒体页面暂只在模拟器构建中启用。接口和媒体行为见 [`app/BSP.md`](../app/BSP.md)。
