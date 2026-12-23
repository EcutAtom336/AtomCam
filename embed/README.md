# AtomCam BK7258 基础工程

基于本机 `/home/zhujiatao/my_proj/armino/bk_idk`（参考提交 `650e754e`）的 `projects/app`。CPU0 完成 SDK 初始化并打印启动信息，使用 GPIO 6 以 0.5 Hz 闪烁背光作板级测试；CPU1/CPU2 沿用 SDK 初始化流程。芯片物理 32 脚对应 GPIO6 并连接背光已确认，但本 IDK 工程的背光闪烁尚未实板验证。尚未启用摄像头、显示控制器、存储、按键或音频驱动。

已在实板验证背光闪烁的嘉立创教程 SDK 工程是 [`atomcam_smp/`](atomcam_smp/README.md)，与本 IDK 工程相互独立。

## 构建

需要 SDK 的 BK7258 构建环境和 Python 依赖，参见 SDK 的 `docs/bk7258/zh_CN/get-started/env-manual.rst`。可使用基于 SDK 安装脚本改写的 `armino_env_setup_venv.sh`：

```sh
cd embed
./armino_env_setup_venv.sh                  # 使用已安装的系统基础工具
# 或 ./armino_env_setup_venv.sh --install-system  # sudo apt 安装基础工具，仅 Ubuntu
source .venv/bin/activate
make bk7258
```

脚本将 Python 包安装到 `.venv/`，将 SDK 指定的 GCC 10.3 工具链下载到 `.tools/`，并在不存在时创建 `config/common/config` 指向该工具链；不会覆盖已有配置。工具链从 Arm 官方地址下载，并以 SHA-256 校验。虚拟环境及本机配置不提交 Git。本机 Ubuntu 26.04 / Python 3.14 环境已用该脚本安装，并成功编译当前基础工程。已通过 WCH-Link UART 烧录到实板，但尚未看到启动日志，启动情况待验证。

也可以手动安装环境。SDK 默认使用 `/opt/gcc-arm-none-eabi-10.3-2021.10/bin` 下的 ARM 工具链；不同路径需按照 SDK 的配置方式调整。运行：

```sh
make -C embed bk7258
# SDK 不在默认位置时：
make -C embed bk7258 SDK_DIR=/path/to/bk_idk
```

构建使用 SDK 根目录下的 `build/embed/`，并可能生成或修改 SDK 内的分区表和打包中间文件；请勿与其他工程并行构建同一份 SDK。SDK 构建脚本对路径中的空格支持有限。`PROJECT=app` 用于选择 SDK 中的 app 分区处理规则，`PROJECT_DIR` 指向本工程，并非构建 SDK 自带 app。

## 分区和硬件注意事项

`config/bk7258/`、`pj_config.mk` 和 `main/vendor_flash.c` 来自 SDK 的 `projects/app`，仅作为构建基线，**不是已验证的 AtomCam 闪存布局**。构建生成 `build/embed/bk7258/all-app.bin` 和 `bootloader.bin`（位于 SDK 目录中）；它们的适用性和烧录方式须先确认。烧录前必须核实模组闪存容量、实际分区、启动方式和打包产物；不要直接将网表中的板载 U5 当作启动 Flash。涉及供电及外围器件的上电检查见 `../docs/BK7258_COMPACT_连接关系与固件参考.md` 和 `../agents.md`。本机曾通过第三方 `bk_loader` 向 WCH-Link 串口写入 `all-app.bin`，工具报告成功；但尚未观察到启动日志，不能据此确认固件正常运行。
