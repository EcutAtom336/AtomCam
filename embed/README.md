# AtomCam BK7258 SMP 基础固件

基于 `bk_avdk_smp` `release/v3.1.1.9` 的 `demo/hello`。包括 CP + SMP AP；分区表仍沿用 Hello 示例，不能与旧 IDK 工程的启动镜像混用。

## GPIO 策略及验证状态

- 用户确认芯片 QFN88 物理 32 脚是 P6/GPIO6，连接背光。由 CP 接管 `GPIO_6`：先解除已有复用，再尝试配置为输出，高、低各 1 秒。背光 MOS 管有外部下拉；用户已确认实板背光闪烁；实际极性和启动瞬态仍须测量。
- AP 默认表所有条目设为 `GPIO_INIT_DISABLE`，不在 AP 启动时应用 Hello 示例的 LCD、DVP、QSPI 等引脚配置。表中的设备名称保留为 SDK 复用元数据，不表示启动时已启用。`GPIO_INIT_DISABLE` 也不会解除更早阶段的复用。
- CP 默认表只保留 GPIO10/11 的原有初始化（下载/日志 UART）；GPIO6 的表项允许 CP 显式解除早期复用。GPIO0/1/5/31/32 不再由 CP 默认表初始化。
- CP 使用 SDK 内部 `gpio_dev_unmap` 强制解除 GPIO6 先前的复用；它不是所有权仲裁。根据本次固件的 AP 链接 map，`bk_qspi_init` 被丢弃，未见当前固件初始化 QSPI1 的证据。以后启用 QSPI1、I2S 等时，必须重新检查调用路径、硬件连接及跨核所有权，禁止静默抢占背光引脚。
- **这不是完整的外设驱动配置**。下表是主板网表中的 U1 符号引脚和预期用途；除 GPIO6 外，这些符号名尚未逐一核实是否对应相同编号的芯片 GPIO。网名也不能单独确定控制器实例、接口模式或电平。各外设驱动尚未启用或验证。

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

搬迁后已重新编译打包，新 `all-app.bin` SHA-256：`edb219e96506f4d0d72d03be58e41ae7fcb6d5be1a3f2bd49a2b31182eeb023a`；该新构建尚未烧录验证。

搬迁前烧录并验证背光的 `all-app.bin` SHA-256：`bebc06acd568abc65393cd2de4e79c7cff3e738d6d3d63d07fd82a1273e5b4a6`。已通过固定 WCH-Link UART 路径烧录，工具报告成功；未做独立读回校验。用户已确认实板背光闪烁；烧录后短暂监听未捕获启动输出，**GPIO6 波形和 AP 启动日志尚未确认**。请在捕获串口日志的同时复位，检查 `AtomCam backlight GPIO6 initialized`、AP READY 和启动波形。不得写 OTP/eFuse。
