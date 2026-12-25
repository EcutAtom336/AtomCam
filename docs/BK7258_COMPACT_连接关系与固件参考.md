# BK7258 COMPACT 连接关系与固件参考

本文依据 `hw/netlist_BK7258_COMPACT.yaml`（schema 1.4）整理，面向板级支持包和驱动开发。`Pxx` 是 U1（LC-OPEN-BK7258-MOD）在网表中的引脚名称，不等同于已确认的 SDK GPIO 编号或复用功能。信号方向、有效电平、时序和外设能力须结合模块资料、芯片资料、SDK 及实板确认；网表只说明连接，不能证明软件配置一定可用。

## 1. 引脚速查

| U1 引脚 | 网络 | 连接 / 用途 |
|---|---|---|
| P0 / P1 | IIC1_SCL / IIC1_SDA | GC2145 控制总线 SBCL / SBDA |
| P2 / P3 / P4 / P5 | SPI1_SCK / CSN / MOSI / MISO | 板载 U5 存储器；SCK 经 R26（0Ω） |
| P6 | BL | 显示背光 MOS 管控制；已确认连接芯片物理 32 脚 GPIO6 |
| P7 | SPK_EN | 同时连接功放 U4 CTRL 和升压 U7 EN |
| P8 | SD_CARD_DET | TF 卡座 U6 CD |
| P9 | F4 | SW2 引脚 3 |
| P10/RXD / P11/TXD | DL_UART_RX / TX | H1 调试/下载串口 4 / 3 |
| P14～P19 | SDIO_CLK、CMD、DATA0～DATA3 | TF 卡座；CLK 经 R33（0Ω） |
| P20 / P21 | SWCLK / SWDIO | H1 引脚 6 / 5；调试协议及复用待确认 |
| P22～P26 | I8080_CSX、RESET、RSX、WRX、RDX | 显示 FPC 控制线 |
| P27 | DVP_MCLK | GC2145 MCLK |
| P28 | F1 | SW2 引脚 2 |
| P29～P31 | DVP_PCLK、HSYNC、VSYNC | GC2145；PCLK 经 R15（0Ω） |
| P32～P39 | DVP_D0～D7 | GC2145 D0～D7，按序对应 |
| P40～P47 | I8080_D7～D0 | 显示数据线，GPIO 编号与数据位顺序相反 |
| P48 / P49 / P50 / P51 | F5 / F3 / F2 / BTN | SW2 引脚 6 / 4 / 1；SW1 按键 |
| P54 / P55 | SENSOR_PWDN / SENSOR_RESET | GC2145 PWDN / RESETB |
| USB_DP / USB_DN | USB_DP / USB_DN | USB1 Type-C 数据线 |
| MICP1/N1、MICP2/N2、MICBIAS | MIC1P/N、MIC2P/N、MICBIAS | 两路麦克风接口及偏置网络 |
| AUDLP / AUDLN | AUDLP / AUDLN | 经耦合网络连接功放 U4 |
| RST | WIRE_1$RST | H1 引脚 2、复位按键 U2 |

## 2. 摄像头：U3 GC2145

- 数据：D0～D7 分别接 P32～P39；HSYNC 接 P30、VSYNC 接 P31、PCLK 经 R15 接 P29、MCLK 接 P27。
- 控制：SBCL 接 P0，SBDA 接 P1；PWDN 接 P54，RESETB 接 P55。PWDN 和 RESETB 分别由 R16、R17（均 10kΩ）下拉到 GND。RESETB 名称暗示低有效，但仍应以器件资料确认。
- 供电：IOVDD 接 VCC_2V8，AVDD 接 AVCC_2V8，DVDD 接 VCC_1V8；后两路分别由 U11（2.8V）和 U9（1.8V）提供。
- IIC1 的外部上拉未在网表中显示；据实板装配信息，SCL、SDA 已额外安装 **1.5kΩ 上拉电阻**。上拉电源及总线波形仍需结合实板确认。
- 初始化前确认供电稳定、MCLK、复位/休眠时序、I²C 地址及速率、DVP 采样边沿和同步极性。
- 实板故障记录：C19（100 nF，U3 D2 / VPIX）对地短路时，外部 AVDD、DVDD 稳定，芯片 ID 和内部测试图正常，但正常光照下实景近黑、强光下出现横纹。该短路已修复。类似故障先断电检查 C19，再检查 C15（B1 / VREF）、C18（C1 / TXLOW）。三者均为芯片内部电源节点，不要外接电源。见 [GC2145 数据手册](GalaxyCore-GC2145.pdf) 第 9–10 页。

## 3. 显示接口与背光

FPC1 是 22P 连接器，网表使用符号引脚名，未给出这些信号对应的物理针脚编号。接口信号命名为 I8080：

| FPC1 | U1 | FPC1 | U1 |
|---|---|---|---|
| D0 / D1 | P47 / P46 | D4 / D5 | P43 / P42 |
| D2 / D3 | P45 / P44 | D6 / D7 | P41 / P40 |
| CS / RESET | P22 / P23 | RS / WR / RD | P24 / P25 / P26 |

FPC1 VDD28 接 VCC_2V8；GND、IM0 和 SDA 接地。网表中 IM1、IM2 同网，并画有分别经 R10（0Ω）接 VCC_2V8、经 R13（0Ω）接地的配置。**据硬件人员确认，这是显示接口模式的兼容设计，实板已正确装配。**网表本身不能说明实际选用的配置或显示接口模式，编写驱动时仍需核对显示屏资料和实装。

背光路径为 VCC_2V8 → R11（10Ω）→ FPC1 LED_A，LED_K → Q1 漏极，Q1 源极接地；P6 经 R12（10Ω）接栅极，R14（10kΩ）下拉。按此连接，P6 高电平倾向于打开背光，低电平关闭；PWM 能力、频率及亮度极性需实测。显示控制器型号、初始化命令、分辨率、读写时序和背光电流不能从网表确定。

## 4. 存储

### 板载 U5：MKDV4GCL 系列 SD NAND

网表物料号为 `MKDV4GCL-ABA`，固件按同系列 `MKDV4GCL-ABB` [规格书](C7500178_NAND%2BFLASH_MKDV4GCL-ABB_规格书_WJ1853671.PDF) 的 SD 2.0 SPI 模式适配，上板请核对实装后缀。U5 是内置控制器的 SD NAND，不是裸 SPI NAND 或 NOR；ABB 标称 4 Gbit，规格书列出实际容量 481 MB，固件从 CSD 读取容量，不使用固定值。

P2 → R26（0Ω）→ CLK，P3 → DAT3，P4 → CMD，P5 ← DAT0，分别对应 SCK、CS、MOSI、MISO。VDD 接 VCC_2V8，在 ABB 的 2.7–3.6 V 规格范围内；仍需测量上电和探测时的实际电压。AP 在 CS/MOSI 拉高时先提供 80 个时钟，再发 SD 初始化命令并读取 OCR/CID/CSD；随后通过硬件 SPI1（GPIO2/4/5，GPIO3 作软件片选）读写 512 字节扇区，作为 FatFs `0:`。启动时以只读扇区回读自测选频，具体档位见 [固件说明](../embed/README.md#板载-sd-nand-与外置-tf-的-fatfs)。

### TF 卡座 U6

| 信号 | U1 | U6 |
|---|---|---|
| CLK | P14 | CLK，经 R33（0Ω） |
| CMD | P15 | CMD |
| DATA0～DATA3 | P16～P19 | DAT0～DAT2、CD/DAT3 |
| 卡检测 | P8 | 独立 CD |

CMD、DATA0～DATA3、独立 CD 分别由 R27～R32（10kΩ）上拉至 VCC_2V8；卡座 VDD 也接 VCC_2V8，无独立电源控制 GPIO。CD 与 DAT3 是独立信号，AP 按 GPIO8 低电平为插卡处理，触点极性需实板验证。TF 使用 BK7258 SDK 的标准 SD 驱动，GPIO14–19 配为原生 4-bit SDIO，初始化使用约 100 kHz，之后切到 13 MHz。不请求 1.8 V 切换；TF 的 2.8 V 供电及总线信号仍需实板验证。TF 对应 FatFs `1:`；AP 对 GPIO8 消抖后自动挂载或注销该卷，并打印插拔及挂载日志，不影响板载 `0:`。两卷均不自动格式化，不涉及 BK7258 启动 NOR。

## 5. 按键和开关

- **SW1 / BTN**：P51 经 R2（10kΩ）上拉至 VCC_2V8，SW1 接地，C5 接地滤波。依据连接，按下为低电平，释放为高电平；软件可做消抖，外部中断边沿按需求选择。
- **SW2 / F1～F5**：F1=P28、F2=P50、F3=P49、F4=P9、F5=P48；分别经 R3～R7（10kΩ）上拉到 VCC_2V8，并各有对地电容。SW2 的 5、7、8 脚接地。固件按用户指定映射为 F1 确定、F2 左、F3 上、F4 下、F5 右，BTN 为快门；物理方向及同时按下时的触点行为仍需实板验证。
- **U2 复位键**：一端接地，另一端接 U1 RST 和 H1-2；这是硬件复位网络，不应作为普通软件按键使用。

## 6. 音频

- **麦克风**：CN1-2 经 C20 接 MICP1，CN1-1 经 C24 接 MICN1；CN2-2 经 C21 接 MICP2，CN2-1 经 C25 接 MICN2。MICBIAS 分别经 R18/R20、R19/R21 向两路正端提供偏置；两路负端分别经 R22、R23 接地。具体麦克风规格及采样配置需确认。
- **播放**：AUDLP 经 C26、R24 接 U4 INP；AUDLN 经 C27、R25 接 U4 INN。U4 VOP/VON 分别接 H3-1/2，扬声器接两端，勿将任一输出当作地。
- **使能**：P7 / SPK_EN 同时接 U4 CTRL 和 U7 EN，并由 R1（10kΩ）下拉；U7 升压输出 VCC_5V 供 U4 使用。软件不能独立控制这两路；CTRL 的使能规则、升压建立时间和防爆音顺序需按器件资料及实板确认。

## 7. USB、调试与电源

### USB Type-C（USB1）

DP1/DP2 接 U1 USB_DP，DN1/DN2 接 USB_DN；CC1、CC2 分别通过 R8、R9（5.1kΩ）下拉到地。VBUS 为 VCC_USB。USB 角色、功能和软件栈支持不能仅凭连接确定，需验证供电与模块能力。

### H1 调试排针

| H1 针脚 | 连接 | 使用说明 |
|---|---|---|
| 1 | GND | 信号地 |
| 2 | U1 RST | 硬件复位 |
| 3 | U1 P11/TXD | 模块发送，接外部接收 |
| 4 | U1 P10/RXD | 模块接收，接外部发送 |
| 5 | U1 P21 / SWDIO | 调试信号，功能待确认 |
| 6 | U1 P20 / SWCLK | 调试时钟，功能待确认 |
| 7 | VCC_BAT | 电池电源网络，**不是固定 3.3V** |

连接外部调试器前确认信号电平、共地与供电方式；不要直接将 H1-7 当作固定 3.3V 输出或未经确认地反向供电。

### 电源注意事项

- H4-1 接 VCC_BAT，H4-2 接 GND；U8 GX4056 的 VBAT 接 VCC_BAT，VCC 经 R36（0Ω）接 VCC_USB。LED1（绿色）由 U8 CHRG 控制，LED2（蓝色）由 STDBY 控制；两者不是 U1 GPIO 控制，状态含义以充电芯片资料为准。
- U10 从 VCC_BAT 产生标为 VCC_2V8 的电源；该网络连接 U1 **名为 `3V3` 的引脚**、显示、TF 卡和 U5。网络名并不能证明电压实测值或模块允许的供电范围，必须核对模块规格并测量。
- VCC_USB 与 VCC_BAT 在网表中通过 R34（0Ω）直接相连，同时 U8 的 VBAT 也接 VCC_BAT。**据硬件人员确认，USB 直供电属于兼容设计，实板已正确装配。**网表不能单独说明所有供电场景下的电池管理行为；使用 USB、电池及充电功能时仍需遵循具体硬件设计和器件规格。
- 网表未显示 U1 直接连接电池电压检测或充电状态 GPIO；不能据此实现电量或充电状态读取。

## 8. 固件联调检查

1. 按已确认的兼容设计及实际装配检查供电，测量各路电压，确认 U1 供电与外设 I/O 电平兼容。
2. 将上述 P 引脚映射到 SDK 的 GPIO、复用功能和具体外设实例；不要仅由网络名推断硬件控制器编号。
3. 先验证 UART、复位和基础 GPIO，再分别验证按键、显示背光、摄像头、音频和两组存储。
4. 驱动中记录经实测确认的时钟、极性、复位延时、I²C 地址、显示型号和卡检测极性；这些参数不能由本网表单独确定。
