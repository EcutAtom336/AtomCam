# AtomCam BK7258 SMP 基础固件

基于 `bk_avdk_smp` `release/v3.1.1.9` 的 `demo/hello`。包括 CP + SMP AP；分区表仍沿用 Hello 示例，不能与旧 IDK 工程的启动镜像混用。

## GPIO 策略及验证状态

- 用户确认芯片 QFN88 物理 32 脚是 P6/GPIO6，连接背光。现在由 AP LCD 驱动接管 GPIO6，设置为高电平常亮；CP 不再驱动该脚。背光 MOS 管有外部下拉，实际极性和启动瞬态仍须实测。
- AP GPIO 表启用 LCD I8080 引脚 GPIO22–26、GPIO40–47 的 LCD 复用，以及 TF 卡 GPIO14–19 的 SDIO 复用，未使用条目仍禁用。ZJY280KP-IF36（ST7789P3）使用 BK SDK 的 I8080 显示控制器，AP 启动后先显示 320×240 RGB565 横屏硬件检测页。
- CP 用户线程在 CP 初始化后投票启动 AP，但不再配置 GPIO6；GPIO10/11 下载/日志 UART 维持原配置，AP 日志经 mailbox 转发至该 UART。后续若恢复 CP 的 GPIO6 使用，须先重新设计跨核所有权，不能与 AP LCD 驱动并用。
- **LCD 引脚按用户确认采用同号配置**：U1 P22–P26 和 P40–P47 对应 SDK 的 GPIO22–26、GPIO40–47；具体 I8080 信号复用和顺序参照 BK7258 SDK 的 `gpio_map.h`。实板已确认 320×240 横屏朝向正确，细字像素错位已消除。

| 主板 U1 符号脚 | 网表连接用途（待验证） |
|---|---|
| P0、P1 | 摄像头 IIC SCL、SDA |
| P2–P5 | 板载存储 SPI/SD 信号 |
| **P6** | **背光 BL；用户确认对应芯片 GPIO6** |
| P7 | 功放及升压使能 SPK_EN |
| P8 | TF 卡检测 |
| P9、P28、P48–P50 | 五向按键 F1–F5 |
| P10、P11 | 下载/日志 UART RX、TX，保留 |
| P14–P19 | TF 卡 SDIO |
| P20、P21 | 调试接口 SWCLK、SWDIO，保留 |
| P22–P26 | 显示器 I8080 控制 |
| P27、P29–P39 | 摄像头 DVP 时钟、同步和数据 |
| P40–P47 | 显示器 I8080 数据 |
| P51 | 按键 BTN |
| P54、P55 | 摄像头 PWDN、RESET |

板级关系来源：`../hw/netlist_BK7258_COMPACT.yaml`，P6/GPIO6 芯片物理脚信息以用户实板确认及 `../docs/BK7258.pdf` 为准。此前通过不同模组符号名推断 P6→芯片 P28 的结论作废。

## LCD 与按键

- AP 在 `bk_init()` 后先初始化 LCD 和 LVGL，显示 `Hardware check`，再检查 GC2145、板载 SD NAND、外置 TF 和按键输入。检测页显示启动时的结果；摄像头或存储检测失败、未插 TF，都不影响继续。检查完成后短按快门 BTN（GPIO51）才进入 Home；方向键和确定键不能跳过，检测时已按住的键须先松开，这次快门也不会传给 Home。若无法初始化按键输入，检测页会显示快门不可用并停留。
- `embed/ap/lcd_display.c` 初始化面板和 GPIO6 背光。横屏使用厂商并口例程的 `MADCTL=0xA0`（相对之前的横屏旋转 180°）、`COLMOD=0x05` 和面板电压/伽马设置；按 `CASET=0..319`、`RASET=0..239` 设置窗口，每张全帧用 `RAMWR` 从窗口起点写入。I8080 主控时钟从 SDK 通用面板的 `LCD_26M` 降为 `LCD_10M`；ST7789P3 手册 §7.4.1 要求 WR 周期至少 66 ns，实际 WR 仍须在 FPC 上测量。
- `embed/ap/ui_port.c` 在 AP 单一任务中驱动 SDK 自带的 LVGL 9.3。LVGL 的 RGB565 绘图缓冲与 LCD 刷屏帧分离；两张刷屏帧在控制器释放后才会被复用。刷屏帧使用 SDK 的 `PIXEL_FMT_RGB565` 打开 BK7258 的 `pfc_pixel_reve`，调整每个 32 位字内两个像素的输出顺序；LVGL 缓冲布局和单个像素的两个字节不变。三张全屏缓冲共约 450 KiB PSRAM，不含 LVGL 对象和任务栈。
- `app/` 是与 [Linux 模拟器](../sim/README.md) 共用的源码。设备支持按键移动 Home 高亮；按确定会显示选中入口暂不可用，按快门会显示 `Shutter | Capture unavailable`。固件尚未启用 DVP 采集、应用层文件浏览或拍摄保存、音频与网络，也不显示模拟电量或时钟。AP 已接入两路 FatFs 卷。
- `embed/ap/keypad.c` 在 AP 的 LVGL 任务中以 10 ms 定时器轮询，按下和释放均做 25 ms 软件消抖。按键由板上电阻上拉，按下为低电平；LVGL keypad 一次报告一个键，松开当前键后才报告下一个。

| 按键 | GPIO | LVGL 键 |
|---|---:|---|
| F3 | 49 | `LV_KEY_UP`（上） |
| F4 | 9 | `LV_KEY_DOWN`（下） |
| F2 | 50 | `LV_KEY_LEFT`（左） |
| F5 | 48 | `LV_KEY_RIGHT`（右） |
| F1 | 28 | `LV_KEY_ENTER`（确定） |
| BTN | 51 | `ATOMCAM_LV_KEY_SHUTTER`（独立快门事件） |

## GC2145 上电检测

- AP 启动时，`embed/ap/gc2145_sensor.c` 拉低 RESETB（GPIO55），启用 24 MHz MCLK（GPIO27），拉低 PWDN（GPIO54），再释放 RESETB。使用 AP 的硬件 I2C1（GPIO0/SCL、GPIO1/SDA，100 kHz；依赖板上外部上拉），从 7 位地址 `0x3C` 读取 `0xF0`、`0xF1`，仅 `0x2145` 判定为 GC2145。
- 识别成功会打印 `GC2145 detected (id=0x2145, I2C1 addr=0x3C)`，然后写入初始化寄存器表。写完会打印 `GC2145 sensor initialized (DVP capture off)`。传感器留在工作状态，但不启动 DVP/DMA、不取帧。
- 未读到 ID 会打印 `GC2145 not detected` 和读失败的寄存器、错误码；ID 不匹配则打印实读 ID。初始化写入失败会打印表项、寄存器和错误码。检测或初始化失败时使传感器进入休眠并关闭 MCLK，不影响 LCD Home。若接着摄像头仍读失败，先检查供电、SCCB 上拉、MCLK 和复位时序。
- 寄存器表和芯片 ID 检测流程来自 [Camemake GC2145 ESP32 DVP Driver](https://github.com/Camemake/GC2145_ESP32_DVP_DRIVER/tree/98530bc88d3f7cee435204521854ce7e8eced37b)（上游 README 标注 MIT）。移植使用 BK7258 的时钟、GPIO、I2C 与日志接口，不引入 `esp32-camera` 或 ESP32 的 DVP 捕获代码。

## 板载 SD NAND 与外置 TF 的 FatFs

AP 使用 Git submodule [`embed/third_party/fatfs`](https://github.com/abbrev/fatfs/tree/30ca13c62615df0d2e9104ab41256985b96590c1) 的 FatFs R0.16 patch 1，不使用 SDK 自带的 FatFs。`ap/storage.c` 提供两路 512 字节扇区读写：

| FatFs 卷 | 设备 | 接口 |
|---|---|---|
| `0:` | U5 板载 MKDV4GCL 系列 SD NAND | GPIO2–5 软件 SPI，单扇区读写并校验读 CRC、写入响应及卡状态 |
| `1:` | U6 外置 TF | GPIO14–19 4-bit SDIO，复用 BK SDK 块设备接口；GPIO8 低电平表示插卡 |

AP 在硬件检测页挂载 `0:`，检测开机时是否插入 TF（插入则尝试挂载 `1:`），随后启动独立任务监测 `1:`。GPIO8 每 20 ms 采样，电平稳定至少 50 ms 才确认卡状态；开机检测时如遇插拔，检测页显示 `Detect unstable`，交由监测任务继续处理。运行中发现插拔时：插卡初始化 SDIO 并挂载，拔卡注销卷并关闭卡驱动。支持 FAT12/16/32、exFAT 和 UTF-8 长文件名；挂载只读，不格式化、不写盘，也不使用 BK7258 的启动 NOR。空白或不兼容的介质会记录 `has no supported filesystem`，用户准备好文件系统后重新插卡即可重试。日志标签为 `AtomCam storage`，串口 115200：无卡开机打印 `TF card not inserted`，插卡打印 `TF card inserted` 和挂载结果，拔卡打印 `TF card removed`；已挂载时还会打印 `1: unmounted (FatFs)`。任一路失败不影响另一路或 Home。

AP 存储任务可包含 `storage.h`，在 `atomcam_storage_acquire()` 成功和 `atomcam_storage_release()` 之间用 `0:/...`、`1:/...` 调用 FatFs API；不是 POSIX VFS 路径，也未接入应用的文件浏览/拍摄保存。拔卡会让旧文件句柄失效，重插后需重新打开；不要在写入期间拔卡，写入完毕先确认 `f_sync()`/`f_close()` 成功。本机未提供实时时钟，新文件使用固定日期。

上板测试无卡开机后运行中插入、拔出、再次插入已知正常的 FAT32 或 exFAT TF 卡，核对 `1:` 的挂载/卸载日志和 `0:` 不受影响；再用有备份的测试介质验证读写及重新插入后回读。U5 网表为 ABA，当前协议按同系列 ABB 资料适配，请核对实装。若 U5 CMD0 无响应，测 2.8 V 供电及 GPIO2–5 波形并完整断电重试；若 U6 始终报缺卡，检查 GPIO8 极性和卡座电源。

## 本机编译

本次使用 `/home/zhujiatao/my_proj/armino/bk_avdk_smp`，SDK commit `c3b560f3b972db7bf3883edaffa3b49060a865cd`。可用 `SDK_DIR=...` 指定其他 SDK 路径。可先运行 `embed/armino_env_setup_venv.sh` 安装本地虚拟环境和工具链。以下示例从仓库根目录执行：

```sh
git submodule update --init --recursive
ROOT="$PWD"
export PATH="$ROOT/embed/.venv/bin:$ROOT/embed/.tools/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH"
make -C embed bk7258 \
  COMPILER_TOOLCHAIN_PATH="$ROOT/embed/.tools/gcc-arm-none-eabi-10.3-2021.10/bin"
```

本机 CMake 4 与该 SDK 的旧链接命令不兼容；当前 SDK 副本中 `tools/build_tools/cmake/project.cmake` 已移除错误的 `>app_memory.txt` 参数。首次全量链接后需从构建日志中分别恢复 AP/CP 的 `Memory region` 输出到对应构建目录的 `app_memory.txt`，再执行上述命令完成构建摘要及打包；切勿把旧镜像的内存用量当成新构建结果。`all-app.bin` 在 `embed/build/bk7258/embed/package/`。搬迁前的构建目录 `embed/atomcam_smp/build/` 保留在本机，但其缓存路径已过期，不能用于新构建。

固件已交叉编译并打包，产物为 `embed/build/bk7258/embed/package/all-app.bin`。用户已在此前版本确认横屏显示正常；六个实体按键仍需上板验证。

## WCH-Link UART 烧录

曾在本机通过 WCH-Link UART 和第三方 Linux 工具 [`bk_loader`](https://github.com/GizClaw/bk_loader) 烧录 BK7258。以下命令按当前工程路径写入完整 `all-app.bin` 到 Flash `0x0`；下载过程会擦写镜像覆盖的 Flash 范围，但**不执行整片擦除**。不要添加 `-c/--chip_all`，也不要使用 OTP/eFuse 相关参数。

烧录工具 `bk_loader` 会随 `embed/armino_env_setup_venv.sh` 一起安装到项目虚拟环境 `embed/.venv/`。如环境已创建，可重新运行该环境准备脚本以安装或更新 loader。确认 WCH-Link 已连接后运行仓库脚本。默认使用本机 by-id 路径、当前构建产物和 `embed/.venv/bin/bk_loader`；若设备路径不同，用 `--port` 替换。脚本会先打印镜像 SHA-256，并支持 `--dry-run` 预览命令：

```sh
embed/flash_bk7258.sh --dry-run
embed/flash_bk7258.sh

# 按实际枚举替换端口，或指定不同镜像/工具
embed/flash_bk7258.sh \
  --port /dev/serial/by-id/你的WCH-Link设备 \
  --image "$PWD/embed/build/bk7258/embed/package/all-app.bin" \
  --loader "$PWD/embed/.venv/bin/bk_loader"
```

参数含义：UART 下载速率 500000、BootROM 握手、DTR/RTS 复位、下载后重启、Flash 起始地址 `0x0`。历史操作中工具报告 `Write flash done` / `Download complete, all pass`，但没有独立读回校验；工具报告成功不等于固件已正常启动。

烧录后监听启动串口（按实际端口替换），然后短按板上复位键：

```sh
PORT=/dev/serial/by-id/usb-wch.cn_WCH-Link_67148F06EBF1-if02
stty -F "$PORT" 115200 raw -echo -crtscts
timeout 20 cat "$PORT"
```

留意 CP 的 `Requesting AP boot`、AP 的 `READY: AtomCam BK7258 AP`、`ZJY280KP-IF36 320x240 landscape` 和 `Hardware checks complete`。分别在断电接入和断电移除 GC2145、开机有卡和无卡的情况下核对检测页和串口日志。确认检测页不会自动进入 Home，方向键和 F1 无法跳过，开机时按住 BTN 需松开后重新短按。短按 BTN 后应出现 `LVGL Home started (GPIO keypad)` 且状态栏仍显示 `Home`；随后逐个按 F3/F4/F2/F5 检查高亮移动，按 F1 检查选中入口提示，再按 BTN 检查是否显示独立的快门提示。检查背光、横屏文字边缘和四角是否正常；串口日志本身不代表 LCD 刷新正常。若轮廓位置正确但颜色异常，优先检查 FPC 上的 RGB565 两字节顺序和数据位；若有散点或断行，优先检查 WR 周期、数据建立/保持时间及 FPC 接触。
