# AtomCam

AtomCam 是一款基于 BK7258 和 GC2145 的便携数码相机。它配有 320×240 横屏、五向键和独立快门，可拍摄 1600×1200 JPEG 照片、录制有声 MP4 视频，并在相册中回放。照片和录像可保存到板载 SD NAND 或外置 TF 卡。

仓库包含相机固件、Linux 模拟器、硬件连接资料和 FreeCAD 外壳设计。**没有开发板也可以先运行模拟器**，体验相机界面和按键操作。模拟器与固件共用 LVGL 应用代码，但各自实现显示、输入、存储和媒体服务；模拟器测试不能代替实板验证。

[查看操作说明](docs/操作说明.md)：从拍第一张照片开始，了解录像、手动对焦、相册回放、USB 导出和休眠唤醒。

## 实拍样片

以下是 AtomCam 在两个室外场景下拍摄的广角和长焦样片。点击图片可查看 1600×1200 的 JPEG 原图。

**拍摄时未安装红外截止滤光片（IR-CUT）**，近红外光进入 GC2145，导致画面偏品红，原本绿色的树叶也呈现粉紫色。

| 广角 | 长焦 |
| :---: | :---: |
| [![场景 1：停车场广角](docs/samples/场景1-广角.JPG)](docs/samples/场景1-广角.JPG) | [![场景 1：停车场长焦](docs/samples/场景1-长焦.JPG)](docs/samples/场景1-长焦.JPG) |
| [![场景 2：楼群与树林广角](docs/samples/场景2-广角.JPG)](docs/samples/场景2-广角.JPG) | [![场景 2：楼群与树林长焦](docs/samples/场景2-长焦.JPG)](docs/samples/场景2-长焦.JPG) |

## 在 Linux 上运行模拟器

以下命令均从仓库根目录执行。

需要 CMake 3.18 或更高版本、C/C++ 编译器、Git，以及 SDL2、libjpeg-turbo、libpng 和 FreeType 开发包。以 Debian / Ubuntu 为例：

```sh
sudo apt install build-essential cmake git libsdl2-dev libjpeg-dev libpng-dev libfreetype-dev
cmake -S sim -B sim/build
cmake --build sim/build -j
(cd sim/build && ctest --output-on-failure)
./sim/build/lvglsim
```

首次配置会从 GitHub 下载指定版本的 LVGL。离线构建、竖屏预览和测试选项见[模拟器说明](sim/README.md)。

- **操作**：方向键或 WASD 移动，Enter 确认，空格键充当快门或返回键。没有摄像头也能浏览主页和设置。
- **存储**：模拟器在启动目录下创建 `.int_disk/` 和 `.ext_disk/`，分别模拟板载盘和 TF 卡。可将照片和音乐放入对应盘的 `photo/` 和 `music/` 目录。
- **Wi-Fi**：连接行为仅为模拟。界面会显示输入的密码，配置文件也会以可逆的十六进制编码保存它。请使用虚构的测试凭据，不要输入真实密码。
- **媒体**：实时取景默认使用 `/dev/video0`，可用 `BSP_CAMERA_DEVICE` 指定其他 V4L2 设备。录制和播放还需 `ffmpeg`、`ffprobe`、`ffplay` 及相应音频设备。

## Xiaomi MiSans 字体

界面使用小米 Xiaomi MiSans 字体，硬件检测页右上角显示 `Font: Xiaomi MiSans`。仓库只提供界面所需的内置点阵 C 数组，不附带独立 MiSans 字体文件。正常构建无需另行下载字体。

若要添加中文界面文字或为相册文件名补充字形，请从[小米 MiSans 官网](https://hyperos.mi.com/font/)获取字体，阅读随附许可后，按[字体使用说明](tools/fonts/README.md)重新生成内置字形，或在本地将 `MiSans-Regular.ttf` 复制到 TF 卡的 `/system/fonts/ui.ttf`。不要将独立字体或外置字库打进发布包。

## 构建 BK7258 固件

另行准备 `bk_avdk_smp` SDK（`release/v3.1.1.9`）。项目默认从仓库同级的 `armino/bk_avdk_smp` 查找 SDK；如果 SDK 位于其他目录，请在构建前设置 `export SDK_DIR=/实际路径/bk_avdk_smp`。环境安装脚本面向 x86_64 Linux，需要基础构建工具和 `python3-venv`，请以普通用户运行。

```sh
git submodule update --init --recursive  # 使用下方脚本生成的源码 ZIP 时跳过此步
./embed/armino_env_setup_venv.sh
./embed/build_bk7258.sh
```

第一步检出 FatFs 和 esp32-camera。安装脚本默认在 `embed/` 下准备 Python 虚拟环境和 ARM 工具链。若已有工具链，可在安装和构建前设置 `COMPILER_TOOLCHAIN_PATH` 指向编译器的 `bin` 目录。构建脚本编译 AP 和 CP，**不会自动烧录**。日志位于 `embed/build/bk7258.log`，镜像位于 `embed/build/bk7258/embed/package/`：

- `all-app_<版本>.bin`：UART 完整烧录镜像。
- `UPDATE_<版本>.ACM`：USB 拖拽升级包。

使用 CMake 4 时请先查看[本机编译说明](embed/README.md#本机编译)，其中记录了 SDK 版本及链接命令所需的修改。**从旧 Hello 分区布局迁移时，须先备份数据，再通过 UART 烧录包含新引导程序的完整镜像，不能直接用 OTA 切换布局。** 详见[启动 NOR 分区与迁移](embed/README.md#启动-nor-分区与迁移)。

使用 `embed/flash_bk7258.sh` 时，请通过 `--port` 或 `PORT` 指定自己设备的串口。脚本不会自动选择设备；先加 `--dry-run` 核对目标串口和镜像。

首次开机等硬件检测完成后，短按快门进入主页，再短按一次进入相机。拍摄和回放的按键说明见[操作说明](docs/操作说明.md)。请等保存完成后再关机或拔卡。

## 打包源码 ZIP

在 Git 仓库中用 Python 3 和 Git 运行，无需先编译：

```sh
git submodule update --init --recursive       # 首次打包前准备子模块
python3 tools/package_source.py               # 工作区：包含已跟踪文件的未提交修改
python3 tools/package_source.py HEAD          # 最近一次提交
python3 tools/package_source.py preview-v1.0  # 指定标签，也可传分支或提交号
```

默认输出到 `dist/`，例如 `dist/AtomCam-preview-v1.0-source.zip`，可用 `-o 目录` 更改输出位置。脚本打包整个仓库的已跟踪文件，包括 `3d/`、`hw/`、规格书和样片，不按目录或扩展名过滤。默认读取工作区，不包含未跟踪文件；指定版本时只读取该提交及其锁定的子模块版本。两种方式都会展开子模块，解压后无需再初始化。

对外分发前，请按[第三方许可与发布检查](THIRD_PARTY_NOTICES.md)核对规格书和模型等资料的分发权限。

## 目录与设计资料

| 目录 | 内容 |
| --- | --- |
| [`app/`](app/) | 两个平台共用的 LVGL 页面及[板级服务接口](app/BSP.md) |
| [`sim/`](sim/) | Linux / SDL2 模拟器、设备服务和 CTest 测试 |
| [`embed/`](embed/) | BK7258 AP、CP 固件、驱动、分区表、测试及烧录升级工具 |
| [`hw/`](hw/) | 主板和模组网表；主板连接以 [BK7258_COMPACT 网表](hw/netlist_BK7258_COMPACT.yaml) 为依据 |
| [`docs/`](docs/) | [引脚连接与固件联调参考](docs/BK7258_COMPACT_连接关系与固件参考.md)及器件规格书 |
| [`3d/`](3d/) | FreeCAD 装配、建模宏、STEP 和 STL 文件；打印前请看 [V12 装配说明](3d/readme.md)，前后壳勿与 V11 混用 |
| [`tools/fonts/`](tools/fonts/) | [外置字库生成、安装与性能测试](tools/fonts/README.md) |

## 许可

除另有声明外，AtomCam 的原创软件代码采用 **GPL-3.0-only**（仅 GNU 通用公共许可证第 3 版），全文见 [LICENSE](LICENSE)。第三方代码、字体及器件资料保留各自的许可和版权声明，包括 [app/LICENSE](app/LICENSE) 中的 MIT 声明。根目录的软件许可不自动适用于硬件网表和机械设计文件。

MiSans 字体适用小米的字体许可，不按 GPLv3 重新授权。其他组件的来源及分发注意事项见[第三方许可与发布检查](THIRD_PARTY_NOTICES.md)。
