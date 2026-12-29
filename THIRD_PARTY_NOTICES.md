# AtomCam 第三方许可与发布检查

根目录 [GPL-3.0-only](LICENSE) 声明适用于未另行授权的原创软件代码，不取代上游许可。第三方字体、器件资料和 SDK 组件仍受各自条款约束。

## 已识别的兼容许可

下列条款允许与 GPLv3 代码组合，但仍须保留原版权、许可及免责声明。分发 Apache-2.0 材料时还须标明修改并保留适用的上游 NOTICE 内容。

| 组件与位置 | 来源及许可 |
| --- | --- |
| 应用移植代码 | 保留 [app/LICENSE](app/LICENSE) 中 Littlev Graphics Library 2019 年的 MIT 声明。Linux 移植来源见 [sim/README.md](sim/README.md)。 |
| 模拟器 LVGL | [sim/CMakeLists.txt](sim/CMakeLists.txt) 固定提交 `90f374e8c264b444af7ccf0a236b43911ca69c12`；[MIT，LVGL Kft 2025](LICENSES/LVGL-MIT.txt)。此声明与应用移植代码的声明不同。 |
| esp32-camera 与 GC2145 驱动 | 子模块 `embed/third_party/esp32-camera`（`823cf9d`）及 [改编的驱动](embed/components/gc2145/gc2145.c)，Espressif，[Apache-2.0](LICENSES/Apache-2.0.txt)。 |
| Beken 配置头 | `embed/ap/config/bk7258_ap/` 下的 `lwipopts_custom.h`、`mbedtls_custom_config_file.h` 及 AP、CP 的 `usr_gpio_cfg.h`，按原文件头适用 [Apache-2.0](LICENSES/Apache-2.0.txt)。 |
| FatFs R0.16 | 子模块 `embed/third_party/fatfs`（`30ca13c`），ChaN，[宽松许可](LICENSES/FatFs.txt)。该文本含年份示例，实际年份以各源码文件头为准，`source/ff.c` 为 2025 年。 |

## 第三方材料与分发范围

1. **公开仓库前核对厂商资料。** `docs/ST7789P3_SPEC_Preliminary_V0.1.pdf` 第 2 页、`docs/BK7258.pdf` 第 76 页及 `docs/ZJY280KP-IF36.pdf` 末尾 Notice 有保密或限制复制、披露的声明。未取得许可时，不要将这些文件纳入公开版本。其他规格书、`hw/` 网表、`3d/` 第三方模型及内嵌模型的装配文件也需核对来源。检查拟公开的 Git 历史和发布包，而不只是最新目录。
2. **Xiaomi MiSans 字体。** `app/fonts/atomcam_font_{12,14,16,18,20}.c` 由 MiSans 转换，[app/sources.cmake](app/sources.cmake) 将其编入两个平台。硬件检测页标明 `Font: Xiaomi MiSans`。仓库不提供独立 MiSans 字体、下载包或外置字库；获取和使用方法见[字体说明](tools/fonts/README.md)。转换、嵌入及分发以对应版本的字体许可为准。另按所用 LVGL 版本核对 Montserrat、Font Awesome 等字形的授权及署名。
3. **固件不能只依据 SDK 根许可判断。** 现有 `embed/build/bk7258/embed/{bk7258_ap,bk7258}/app.map` 显示固件链接了 Beken SDK 的 `libfdk_aac_enc.a`、`libaacdec.a`、`libhelix.a`、`libwifi.a`、`libbk_phy.a` 等预编译库。逐库核实版本、分发授权、GPL 兼容性及对应源码可得性，尤其是 FDK AAC；不能凭库名确定许可。还需核对 [USB 驱动](embed/ap/usb_musb.c) 直接包含的 SDK 源码和 [环境安装脚本](embed/armino_env_setup_venv.sh) 的上游授权。核实前不建议分发 UART 镜像或 OTA 包。
4. **按实际发行包补齐声明。** 模拟器需核对 SDL2、JPEG、PNG、FreeType 等实际链接版本。FFmpeg 工具以外部进程调用；若随包提供，另核对其构建选项和许可。分发 GPL 二进制时按第 6 条提供完整对应源码、构建配置及脚本，适用时还须提供安装信息。
