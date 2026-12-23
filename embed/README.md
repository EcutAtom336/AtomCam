# AtomCam BK7258 SMP 基础固件

基于 `bk_avdk_smp` `release/v3.1.1.9` 的 `demo/hello`。包括 CP + SMP AP；分区表仍沿用 Hello 示例，不能与旧 IDK 工程的启动镜像混用。

## GPIO 策略及验证状态

- 用户确认芯片 QFN88 物理 32 脚是 P6/GPIO6，连接背光。现在由 AP LCD 驱动接管 GPIO6，设置为高电平常亮；CP 不再驱动该脚。背光 MOS 管有外部下拉，实际极性和启动瞬态仍须实测。
- AP GPIO 表启用 LCD I8080 引脚 GPIO22–26、GPIO40–47 的 LCD 复用，其余未使用条目仍禁用。ST7789T3 由 SDK 显示框架初始化，AP 启动时会提交 RGB565 彩条测试画面。
- CP 用户线程在 CP 初始化后投票启动 AP，但不再配置 GPIO6；GPIO10/11 下载/日志 UART 维持原配置，AP 日志经 mailbox 转发至该 UART。后续若恢复 CP 的 GPIO6 使用，须先重新设计跨核所有权，不能与 AP LCD 驱动并用。
- **LCD 引脚按用户确认采用同号配置**：U1 P22–P26 和 P40–P47 对应 SDK 的 GPIO22–26、GPIO40–47；具体 I8080 信号复用和顺序参照 BK7258 SDK 的 `gpio_map.h`。显示初始化/刷新尚未实板验证。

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

## 本机编译

本次使用 `/home/zhujiatao/my_proj/armino/bk_avdk_smp`，SDK commit `c3b560f3b972db7bf3883edaffa3b49060a865cd`。可用 `SDK_DIR=...` 指定其他 SDK 路径。可先运行 `embed/armino_env_setup_venv.sh` 安装本地虚拟环境和工具链。以下示例从仓库根目录执行：

```sh
ROOT="$PWD"
export PATH="$ROOT/embed/.venv/bin:$ROOT/embed/.tools/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH"
make -C embed bk7258 \
  COMPILER_TOOLCHAIN_PATH="$ROOT/embed/.tools/gcc-arm-none-eabi-10.3-2021.10/bin"
```

本机 CMake 4 与该 SDK 的旧链接命令不兼容；当前 SDK 副本中 `tools/build_tools/cmake/project.cmake` 已移除错误的 `>app_memory.txt` 参数。首次全量链接后需从构建日志中分别恢复 AP/CP 的 `Memory region` 输出到对应构建目录的 `app_memory.txt`，再执行上述命令完成构建摘要及打包；切勿把旧镜像的内存用量当成新构建结果。`all-app.bin` 在 `embed/build/bk7258/embed/package/`。搬迁前的构建目录 `embed/atomcam_smp/build/` 保留在本机，但其缓存路径已过期，不能用于新构建。

搬迁后已重新编译打包，新 `all-app.bin` 位于 `embed/build/bk7258/embed/package/all-app.bin`。本次屏幕驱动改动已重新构建，但**尚未烧录或实板验证**。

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

留意 CP 的 `Requesting AP boot`、AP 的 `READY: AtomCam BK7258 AP`、ST7789 初始化日志和背光常亮；本次 LCD/背光实板效果仍待验证。
