# AtomCam BK7258 SMP 应用固件

基于 `bk_avdk_smp` `release/v3.1.1.9` 的 `demo/hello`。包括 CP + SMP AP；启动 NOR 使用本项目的 8 MiB 分区表，不能与旧 IDK 工程的启动镜像混用。

## GPIO 策略及验证状态

- 用户确认芯片 QFN88 物理 32 脚是 P6/GPIO6，连接背光。现在由 AP LCD 驱动接管 GPIO6，设置为高电平常亮；CP 不再驱动该脚。背光 MOS 管有外部下拉，实际极性和启动瞬态仍须实测。
- AP GPIO 表启用 LCD I8080 引脚 GPIO22–26、GPIO40–47 的 LCD 复用，以及 TF 卡 GPIO14–19 的 SDIO 复用，未使用条目仍禁用。ZJY280KP-IF36（ST7789P3）使用 BK SDK 的 I8080 显示控制器，AP 启动后先显示 320×240 RGB565 横屏硬件检测页。
- CP 用户线程在 CP 初始化后投票启动 AP，但不再配置 GPIO6；启动 AP 前仅关闭 CP Shell 回显，保留 UART0 RX，以便 `bk_loader` 通过 H1 发送 `reboot`。H1 仍可输入 CLI 命令，关闭回显不会过滤串口噪声。AP 日志经 mailbox 转发至该 UART。后续若恢复 CP 的 GPIO6 使用，须先重新设计跨核所有权，不能与 AP LCD 驱动并用。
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

- AP 在 `bk_init()` 后先初始化 LCD 和 LVGL，显示 `Hardware check`，再检查 GC2145、板载 SD NAND、外置 TF 和按键输入。板载 SD NAND 无法挂载或快门输入不可用时停留在检测页。板载盘未就绪或读盘失败时，等待 100、200 ms 后各重试一次，重新以 250 kHz 识别，仅用晶振选档（最高 13 MHz）。若仍显示 `Mount failed`，可按快门手动重试板载盘，成功后再按一次进入 Home，不重复启动 TF 监测、不格式化；写入中断后状态未知的保护不允许通过此路径解除。GC2145 启动失败时会等待 100 ms 后完整重试一次。未插 TF 或摄像头检测失败不影响进入 Home。检查完成后短按快门 BTN（GPIO51）才进入 Home；方向键和确定键不能跳过，检测时已按住的键须先松开，这次快门也不会传给 Home。若无法初始化按键输入，检测页会显示快门不可用并停留。
- `embed/ap/lcd_display.c` 初始化面板和 GPIO6 背光。`native-sync` 保持 LVGL 320×240 横屏，`ui_port.c` 在原有刷屏缓冲中分块旋转 `(x,y) → (y,319-x)`，替代旧 `MADCTL=0xA0`。面板改用 `MADCTL=0x00`、`COLMOD=0x05`，窗口 `CASET=0..239`、`RASET=0..319`，控制器与帧描述符均为 240×320。ST7789P3 手册 §7.4.1 要求 WR 周期至少 66 ns，实际 WR 仍须在 FPC 上测量。
- 无 TE 诊断：`lcd_display.c` 的 `ATOMCAM_LCD_MHZ` 默认 30（SDK 时钟档不等于实测 WR）。旧横屏版 10/20/30 档整帧约 32.65/16.33/10.90 ms，面板扫描周期约 17 ms。首帧前暂借 GPIO22、24–26、40–47 模拟 I8080 读取 `0x45`，恢复引脚后打印两行 `GSCAN`，时间为整组 16 次采样的总微秒数。检查行号是否在约 0–343 之间前进并回绕；恒值、越界或异常跳变需核对 RD 和数据线。显示任务每帧 `RAMWR` 前重新读取 GSCAN，等待第 286–334 行再开始写入，目标是落后本轮扫描、领先下一轮。此窗口按 30 档选择，低速档不可直接沿用。读值越界或等待超时（约 22 ms）则直接刷屏。`GSCAN sync` 报告未命中次数及最大等待时间；命中不代表实物一定无撕裂。缩短 UXGA 消隐前的实板 30 档测试已确认横屏方向不变、原有右上至左下的斜向撕裂消失，当时预览约 18 fps；一组 60 帧统计 `RAMWR to EOF` 平均 10899 µs、最大 10907 µs，`GSCAN sync` 未命中 0 次、最大等待 10313 µs。后续回归应同时核对动态画面和统计。进入相机连续预览，每 60 个有效样本打印 `RAMWR to EOF` 平均和最长耗时，测量从发送命令前到 SDK 在新帧 EOF 释放旧帧，含中断延迟，不是面板扫描周期。
- `embed/ap/ui_port.c` 在 AP 单一任务中驱动 SDK 自带的 LVGL 9.3。LVGL 的 RGB565 绘图缓冲与 LCD 刷屏帧分离；两张刷屏帧在控制器释放后才会被复用。刷屏帧使用 SDK 的 `PIXEL_FMT_RGB565` 打开 BK7258 的 `pfc_pixel_reve`，调整每个 32 位字内两个像素的输出顺序；LVGL 缓冲布局和单个像素的两个字节不变。三张全屏缓冲共约 450 KiB PSRAM，不含 LVGL 对象和任务栈。
- `app/` 与 [Linux 模拟器](../sim/README.md) 共用应用页面。固件启用了 Camera、Gallery、Files 和 Settings。视频录制、视频播放、音乐播放器和 Wi-Fi 尚未接入；不显示模拟电量或时钟。
- `embed/ap/keypad.c` 在 AP UI 任务中约每 10 ms 轮询，按下和释放均做 25 ms 软件消抖。按键由板上电阻上拉，按下为低电平。开机时走 LVGL keypad；进入应用后向 BSP 回调发送按下/释放事件，松开当前键后才报告下一个。

| 按键 | GPIO | LVGL 键 |
|---|---:|---|
| F3 | 49 | `LV_KEY_UP`（上） |
| F4 | 9 | `LV_KEY_DOWN`（下） |
| F2 | 50 | `LV_KEY_LEFT`（左） |
| F5 | 48 | `LV_KEY_RIGHT`（右） |
| F1 | 28 | `LV_KEY_ENTER`（确定；本地硬件检测页运行[字体 benchmark](../tools/fonts/README.md)） |
| BTN | 51 | `ATOMCAM_LV_KEY_SHUTTER`（独立快门事件） |

## 应用操作

| 页面 | 操作 |
|---|---|
| Home | 方向键移动，确定打开入口；短按快门松开进入 Camera，长按约 1 秒后松开进入深睡，再按快门唤醒 |
| Camera | 短按快门保存下一张有效 JPEG，长按约 1 秒返回 Home。连续硬编和取景不因拍照切换模式，写卡期间继续取景，可退出但不接受第二次拍照 |
| Gallery | 硬件解码 JPEG 照片和缩略图，兼容 24 位非压缩 BMP，支持确认后删除；其他媒体不提供预览 |
| Files | 确定打开盘符或文件夹；短按快门返回上一级，长按回 Home。每目录最多列出 48 项 |
| Settings | 选择照片保存盘；进入时查询两路总容量，选中容量行按确定再查询该盘剩余空间 |

## 低功耗与唤醒

硬件检测页和 Home 在无按键操作 **30 秒**后关闭背光。任意键亮屏，首次按键不执行操作。硬件检测页始终不休眠。Home 在 USB 主机通信正常时不自动休眠，也不响应长按快门休眠；本板没有 VBUS 检测，纯充电线无法识别，主机挂起 USB 总线与拔线一样按断开处理。断开后按上次按键起算，**累计 120 秒**进入深睡，超时后拔线会立即进入深睡。深睡后只能用快门唤醒。其他应用页面不计时。自动深睡遇到照片任务会等任务完成；若休眠请求失败，亮屏显示原因并重新计时。

在 Home 选中「重启」后按 F1，设备同步存储并重启到硬件检测页。照片保存中、存储同步失败或 HID 已接收远程请求时不执行本地重启。

仅在 Home 开始的快门长按有效。看到 `Release shutter to sleep` 后松开，避免原按键立即唤醒。照片仍在保存、存储锁忙、同步失败或 HID 已接收远程请求时不进入深睡。Camera、Files 长按返回 Home 的那次松手不会触发休眠。

- 板载 U5 是 SPI 模式 SD NAND，TF 使用 SDIO，两者共用不可单独关断的电源。先同步并卸载，再释放控制器；保持 GPIO3（CS）高、GPIO2 和 GPIO14（CLK）低，让介质在停钟时待机。不是物理断电，也不向 SD 设备发送 NOR 休眠命令。启动 NOR 由 SDK 管理，不在运行中的 XIP 代码里手动关停。
- 关闭 USB、停止 DVP、释放 I²C、关闭 GC2145 MCLK，保持 GPIO54（PWDN）高，GPIO55（RESETB）拉低后由板上下拉维持。关闭背光，向 ST7789 发送 DISPOFF、SLPIN。
- CP 的 `usr_gpio_cfg.h` 使用静态 GPIO51 低电平唤醒，替代 SDK 默认的 UART RX 唤醒。BK7258 深睡唤醒会重启；硬件检查通过后自动进入 Home，按住的唤醒键需先松开。普通开机仍需按快门确认。

实板验收：有卡、无卡分别测整机待机电流、两路 CLK、CS、PWDN 和 MCLK；长按唤醒键不应误开相机。多次休眠后检查两盘文件、取景与保存，并确认冷启动仍停在检测页。GPIO54 外接 10 kΩ 下拉，保持高电平时会有静态电流。

## GC2145 取景与拍照

- AP 启动时，`embed/ap/gc2145_port.c` 拉低 RESETB（GPIO55），启用 24 MHz MCLK（GPIO27），拉低 PWDN（GPIO54），再释放 RESETB。使用 AP 的硬件 I2C1（GPIO0/SCL、GPIO1/SDA，100 kHz；依赖板上外部上拉），从 7 位地址 `0x3C` 读取 `0xF0`、`0xF1`，仅 `0x2145` 判定为 GC2145。
- 初始化采用 [乐鑫 esp32-camera 的 GC2145 配置](https://github.com/espressif/esp32-camera/tree/823cf9d4056e47a926a095d9f7a3a250a9ee99cd/sensors)，全幅 1:1 输出 1600×1200 YUYV。当前 UXGA 采集实测 **22.0 fps**（提交 `189d3d1`）。24 MHz MCLK 下保持 `0xF8=0x84`、`0xFA=0x00`，将水平消隐 HB 从 342 缩短至 224（`0x05–0x06=0x00E0`），垂直消隐 VB 从 128 缩短至 32（`0x07–0x08=0x0020`）。保留原曝光阶梯（工频防闪效果需实测），使用传感器自动曝光和白平衡。格式、同步、裁剪、尺寸和输出使能必须校验通过。子采样寄存器 0x99 在模式切换后可能暂时读到旧值，间隔 100 ms 最多读三次，持续不匹配会告警。
- 直编实测：原消隐下 `0xF8=0x82/0x83/0x84` 分别约为 11/14.7/18.4 fps；提高至 `0x85/0x86` 会触发 `ENC_SLOW`，无 JPEG EOF。保持 `0x84`，VB=32、HB=224 时达到 22.0 fps，连续 444 帧 JPEG 无 IRQ 错误；HB 降至 192 或 128 会触发 YUV 分辨率错误，无 JPEG EOF。采集帧率不代表 UI 刷新率或录像落盘帧率。
- 录像带宽估算：若平均每帧与一次实拍样本（38,135 字节）相同，22 fps 的 MJPEG 加 32 kbps AAC 约需 0.843 MB/s（未计封装）。单张照片实测 `0:` 板载 SD NAND 写数据 252 ms、总计 423 ms，`1:` 外置 TF 写数据 20 ms、总计 89 ms。单张保存包含创建、同步关闭和重命名，不能代替连续写入测试。评估录像时应在预览开启下向同一文件连续写入，记录平均帧大小、持续吞吐、最长写入及同步阻塞和队列峰值。
- 打开相机时启动 DVP → JPEG 连续硬编，退出时停止。`embed/ap/dvp_stream.c` 使用两组 8 行 SRAM 缓存（共 50 KiB）。行中断从每个 5×5 单元中心提取一个包含对应亮度和色度的 32 位字，每帧写入 300 KiB 预览样本，不再向 PSRAM 送整张 3,840,000 字节的 YUV。每帧应有 150 组交替的行中断；不完整的预览不显示，不影响独立通过校验的 JPEG。
- 两个交替的 PSRAM 槽各含 1280 KiB JPEG DMA 输出和 300 KiB 预览样本。CPU0 相机任务验证 DMA 长度、JPEG 头、尺寸和结束标记后将对应样本转成 320×240 RGB565。LVGL 持有当前显示图直到下一张替换。处理跟不上时丢弃新帧，不覆盖正在读取的槽。连续 1.5 秒无有效 JPEG 时重启一次接收器。
- 黑屏排查：本板曾因 U3 D2（VPIX）去耦电容 C19 对地短路，芯片 ID、内部彩条正常但实景几乎全黑。外部 AVDD/DVDD 正常不能排除内部电源故障，详见 [硬件参考](../docs/BK7258_COMPACT_连接关系与固件参考.md)。

- 快门短按记录当前 JPEG EOF 序号，仅将之后的首张有效 JPEG 复制到独立缓冲，后台任务写入所选盘的 `photo/IMGnnnnn.JPG`（至少五位，超过 99999 后扩位），同步并关闭后再发布文件。Auto/External 优先使用已挂载的 TF，不可用时回退到板载 SD NAND；Internal 始终使用板载。已开始的写入若失败，不会改写到另一块盘。写入预算为 TF 20 秒、板载 SD NAND 60 秒（当前扇区传输仍受底层超时约束）；超时不发布照片。串口记录保存路径和耗时，慢写时约每两秒报告进度，失败时记录阶段及 FatFs 错误码。

照片编号从 0 开始，内置、外置两条序列分别保存在板载 `0:/INTSEQ.DAT`、`0:/EXTSEQ.DAT`，请勿删除。进入拍照界面时在后台为当前目标盘准备编号，每次挂载后首次准备会扫描一次目标目录，兼容已有的 JPG、JPEG、BMP 和残留 TMP，不创建照片目录或临时文件。重复进出界面复用剩余编号；立即按快门时由保存任务等待准备完成。实际保存时重新选盘，若已换卡、准备未成功或编号用完，则按需补预留。删照片、重启、换卡或格式化 TF 不会重置序列，插入编号更高的 TF 会推进外置序列。每组 8 个编号：预留时交替写入两个扇区中的一个并同步预留上限，实际拍摄时从 RAM 分配。重启或重新挂载会放弃该卷未用的编号（只进界面未拍摄时最多跳过 8 个），保存失败也可能跳号。同一次挂载已同步预留的 TF 编号可以在板载盘暂不可用时继续使用；换卡、重新挂载或耗尽后需要板载盘重新预留。新一组预留失败时，即使拍到 TF 也会报错，不回绕或覆盖旧照片。`Photo save` 日志将创建过程拆为 `mkdir photo`、`stat photo`、`target volume`、`reserve ID`、`stat JPG`、`open TMP`；准备编号或保存失败时 `Photo disks` 显示两块盘的状态。

打开相机时按 BK7258 SDK H.264 驱动的设置将视频时钟配置为 480 MHz 二分频，串口 `Video clock sel/div` 输出修改前后的寄存器值（目标 `1/1`），退出时恢复。开机自检后立即休眠 GC2145；首次请求取景帧时由相机线程重新初始化传感器。退出取景或启动、重试失败时，线程停止 DVP 后释放 I²C、拉高 PWDN、拉低 RESETB 并关闭 24 MHz MCLK。连续预览时串口每约 5 秒输出 `Direct UXGA`（本周期有效 JPEG 帧率、UI 取帧率、有效帧数及平均字节数）和 `Direct IRQ total`（本次打开以来的累计计数）。`sm0/sm1` 是两组行中断数；`incomplete` 是预览行组不完整帧数；`fifo/res/slow/jpeg/dma/bad/drop/reset` 分别为 FIFO 溢出、分辨率错误、编码过慢、JPEG 硬件错误、DMA 长度异常、JPEG 校验失败、丢帧和 VSYNC 恢复次数。`Direct JPEG` 表示本次保存的压缩数据大小。`Photo saved` 显示含编号、同步和发布的端到端 KiB/s；`NAND incl. ID` 统计板载 CMD24/25 尝试次数、成功的 ACMD23 次数、CMD25 接受块数占比和平均块数。`NAND busy us` 分列写响应后与停止阶段的累计等待、单次最长等待，以及按 100/500/1000/5000/20000 µs 分界的六档等待次数。保存到 TF 时，板载统计反映外置编号的开销；没有板载写入则不打印这两行。

Player 播放根目录 `music/` 下的 MP3、OGG、WAV 和 FLAC 文件，扩展名不区分大小写，最多 256 首。优先使用已挂载的外置 TF 卡，否则使用板载存储。进入时播放上次选择的曲目或第一首。F1 暂停/继续，上下短按调音量、长按 1 秒打开列表，左右短按跳转 10 秒、长按 1 秒切歌。列表内上下选择、F1 确认，快门键返回。播放页按快门停止并退出。具体编码、采样率、时长显示及跳转能力取决于 BK7258 SDK 解码器。

图库按文件内容识别 JPEG。硬解路径支持本机 1600×1200 和旧版 480×320 照片，以及不超过 1280 KiB、宽高分别为 16 和 8 的倍数、单边不超过 2048 且总像素不超过 1600×1200 的基线 4:2:2 JPEG。其他 JPEG（例如渐进式、4:2:0）不提供软件回退。

主机验证 JPEG 头、像素格式、CRC16 全部状态/字节组合和双卷 FatFs 编号行为：

```sh
cc -std=c11 -Wall -Wextra -Werror -Iembed/ap embed/tests/home_idle_test.c -o /tmp/atomcam-home-idle-test && /tmp/atomcam-home-idle-test
cc -std=c11 -Wall -Wextra -Werror -Iembed/ap embed/tests/jpeg_test.c -o /tmp/atomcam-jpeg-test && /tmp/atomcam-jpeg-test
ff=embed/third_party/fatfs/source
cc -std=c11 -O2 -Wall -Wextra -Iembed/ap -I"$ff" -include embed/ap/atomcam_ffconf.h \
  embed/tests/storage_test.c embed/ap/photo_id.c "$ff/ff.c" "$ff/ffunicode.c" \
  -o /tmp/atomcam-storage-test && /tmp/atomcam-storage-test
```

### GC2145 驱动与上游依赖

- `embed/third_party/esp32-camera` 是固定版本的 Git 子模块。仅从 `sensors/private_include/gc2145_settings.h` 读取默认寄存器表，不编译 ESP-IDF 代码。子采样算法从同版本的 `sensors/gc2145.c` 移植，升级子模块时需单独核对算法与初始化序列。
- `embed/components/gc2145/` 为通用 C 驱动。`gc2145_init()` 复位、加载默认表并设置模式；`gc2145_set_mode()` 更新取景窗口、子采样和格式，进入 UXGA 还会设置时序。支持 YUYV 和 RGB565，最大 1600×1200，宽高须为正偶数。移植到其他平台时实现 `gc2145_port.h` 的 SCCB 读写、延时和校验报告接口。
- `embed/ap/atomcam_gc2145.h` 和 `gc2145_port.c` 负责 BK7258 上电复位、总线和生命周期。当前 `dvp_stream.c` 按 1600×1200 YUYV 直编和 5:1 预览采样配置；切换分辨率或格式前必须停收 DVP，并同步修改采集端尺寸、内存预算及解码，不能仅调用驱动切换模式。

从仓库根目录运行主机测试（不依赖 BK SDK）：

```sh
git submodule update --init --recursive
cc -std=c11 -Wall -Wextra -Werror -Iembed/third_party/esp32-camera \
  -Iembed/components/gc2145 embed/components/gc2145/gc2145.c \
  embed/components/gc2145/tests/test_gc2145.c -o /tmp/atomcam-gc2145-test
/tmp/atomcam-gc2145-test
```

## 板载 SD NAND 与外置 TF 的 FatFs

AP 使用 Git submodule [`embed/third_party/fatfs`](https://github.com/abbrev/fatfs/tree/30ca13c62615df0d2e9104ab41256985b96590c1) 的 FatFs R0.16 patch 1，不使用 SDK 自带的 FatFs。`ap/storage.c` 提供两路 512 字节扇区读写：

| FatFs 卷 | 设备 | 接口 |
|---|---|---|
| `0:` | U5 板载 MKDV4GCL 系列 SD NAND | GPIO2/4/5 硬件 SPI1，GPIO3 软件片选。以 250 kHz 识别；正式应用使用 DS，首选 24.576 MHz（SDK 标准 APLL 98.304 MHz，DIV=2），不发 NAND CMD6、不采用实验 APLL 参数。以 CRC 校验和扇区回读比对选档，失败则降频，最终回测 250 kHz。轮询部分使用最多 32 字节 burst，为取景期间任务被抢占留出 FIFO 余量。单次传输轮询上限 25 ms，超时前复查硬件状态。`SPI1 timeout` 区分 RX 与 TX-finish；`CMD25 unsafe` 记录批次进度和是否尝试发送停止令牌。读写流状态不确定时禁止继续访问板载盘，需重启。选频和单扇区读取用 CMD17，连续读取用 CMD18，每批最多 32 扇区，逐块核对 CRC16，保持 CS 有效发送 CMD12 并等待就绪；仅在明确返回非法命令时回退 CMD17。连续写入使用 CMD25（每批最多 32 个扇区），按实际批长发送 CMD55 + ACMD23 预擦除提示，明确不支持则关闭提示（可定义 `ATOMCAM_NAND_ACMD23=0` 对照测速）。逐块检查数据响应、每批结束后检查卡状态；卡明确不支持时退回 CMD24，不重试部分完成的批次。 |
| `1:` | U6 外置 TF | GPIO14–19 4-bit SDIO，GPIO8 低电平表示插卡。以约 100 kHz 识别、13 MHz 建立基准；默认按 40 → 32 → 26.67（SDK 27M，320/12）→ 20 → 13 MHz 试速，选首个连续 3 次回读第 0 扇区一致的档位。读测失败后重新初始化再降档；超过 25 MHz 须先通过 CMD6 High Speed 协商，协商失败则跳过剩余高速档。`ATOMCAM_TF_MAX_MHZ` 默认 40，设为 20 可跳过高速模式。CMD6 确认 HS 后使用上升沿 `samp_sel=1`，初始化、DS 和降档重初始化使用下降沿 `0`。挂载打印模式、Hz 和实际采样边沿。试速只读不写。 |

正式应用在 24.576 MHz 选档通过后申请 SPI1 双向 DMA，以 CMD17 回读第 0 扇区复核；成功后打印 `SD NAND DS SCK=24576000 Hz read=DMA+PIPE write=JPEG/F3 CMD25 DMA+CRC, other POLL`。CMD18 使用两个 512 B 对齐 SRAM 缓冲交替接收，校验上一块 CRC16 后才复制到 FatFs 缓冲区，批末单独校验尾块。DMA 资源不足或低频档使用轮询；DMA 复核失败则本轮初始化失败，运行中传输或 CRC 错误不静默重读。仅在持有存储锁时，JPEG 和 F3 的单次 `f_write` 允许板载盘直接从调用者缓冲区写出的 CMD25 完整扇区使用 DMA，CPU 并行计算 CRC16。返回即撤销授权，包括短写和失败。CMD24、非整扇区尾部、FAT 元数据、照片编号、配置文件和 USB 写入仍用轮询。TF 保持原路径。保存照片时 `NAND JPEG CMD25 DMA blocks` 是实际完成的 DMA 扇区数；`full JPEG sectors` 包含可能拆为 CMD24 的完整扇区，`tail` 是不足 512 B 的余数。实板验证时选 Internal，核对保存、相册回读及断电重启后的照片。此前的 PIPE 速度是只读诊断直接收进对齐内存的结果，不含正式应用的复制开销。从高速诊断切回正式固件必须完全断电再启动。

挂载日志显示实际簇大小。JPEG 按 16 KiB 分块写入；FatFs 仍会按簇拆分，TF 保留 SDK 单扇区写入保护。

**手动存储测速（会写入）**：在 `Hardware check` 板载卷就绪后按 **F3（上）选板载 SD NAND** 或 **F4（下）选外置 TF**，按快门确认；F2 取消或请求停止（等待正在进行的 I/O 结束）。USB 共享与测速互斥。不要拔卡或断电。屏幕显示轮次，串口查 `IOBench`。每盘至少留 5 MiB 空间，常规模式两盘各 8 轮，每盘写入、回读各 32 MiB；可选 TF 诊断最多各 40 MiB。每轮独占存储锁下的根目录 `ACBENCH.TMP`，仅新建，结束后删除；同名文件存在时直接失败，异常断电残留需自行核对后清理。

- **常规测速（默认）**：F4 保持 TF 挂载时的模式、采样边沿和时钟，按下述 8 轮测试。每轮用伪随机数据写入，关闭重开后核对长度和全文件 CRC32。默认使用原始 SDK 驱动，不屏蔽写响应告警。
- **实板依据**：同卡 HS 40/20/13 MHz 下降沿共 24596 次写响应全部为 `0x5`，上升沿 24591 次全部为 `0x2`；DS 20/13 MHz 两种边沿均正常。10 轮 CRC32 均匹配、TX 等待超时为 0。此结果针对该板卡组合，非所有卡的保证。
- **可选 TF 双边沿对照**（AP CMake 选项 `ATOMCAM_TF_EDGE_DIAG=ON`，默认 `OFF`，仅此模式替换 F4 并编入统计驱动）：按 HS 挂载频率（通常 40 MHz）、HS 20、HS 13、DS 20、DS 13 MHz 顺序，每组依次测试 `samp_sel=0`（下降沿）、`1`（上升沿）。在 13 MHz 通过 CMD6 切换模式并检查功能号。原本为 DS 时只测不超过挂载频率的 DS 档。每轮先以原边沿在 13 MHz 更新第 0 扇区基准，目标配置连续回读比对 3 次，通过才写入。探测失败则跳过该轮写入，恢复原边沿并通过保底读测后才继续，最终标记测试不完整（failed）。每档按 128 KiB 分块写入 4 MiB 伪随机数据，同步、关闭、重开并核对长度和全文件 CRC32。文件操作或 CRC 校验失败、取消即停止，每轮恢复原边沿，退出尝试恢复原模式和时钟；恢复高速前先在 13 MHz 确认 CMD6 成功，恢复失败则使卷失效并唤醒插拔监测任务。`MATCH` 仅证明本次即时回读一致，不保证断电持久性。串口 `WR_STATUS` 统计每档写完成中断最终状态（含文件系统元数据），不是重试次数。`tx_timeout` 单独统计 SDK 等待 TX 完成信号量失败次数；即使 CRC 匹配也需检查。仅测速时用计数代替逐块告警，不改变 SDK 的完成通知。`ap/tf_bench_driver.cmake` 在构建目录生成带统计的驱动副本，不修改共享 SDK。请用已备份的测试卡。
- NAND 和常规 TF：每轮 4 MiB，前六轮以 4/16/32/64/128/256 KiB 为 FatFs 调用大小，文件自然增长、末尾同步。第七轮 128 KiB、每 1 MiB 同步；第八轮 128 KiB、`f_expand` 连续预分配、末尾同步；与第五轮比较。碎片过多时最后一轮可能失败。驱动仍会拆分请求（NAND CMD18/CMD25 最多 32 扇区，TF 无限时路径最多 64 扇区）。
- `write` 包括同步，不含创建、预分配和删除；`raw` 仅计 `f_write`，不是裸盘速度。`alloc`、`sync_total/max` 和单次写入 `avg/p95/p99/max` 单位为 µs。`read` 仅计 `f_read`。两盘均使用伪随机数据，写速不含数据生成和文件 CRC32 计算，关闭重开后核对长度及全文件 CRC32。NAND 另报写入阶段的命令和 Busy 时间。此测试不启动预览；每轮数据量有限，判断能否录像还要做带预览的长时间测试。

**F3 写 DMA 试验（以下为接入 JPEG 前的验证记录）**：先备份重要数据，使用有至少 5 MiB 空闲空间的测试板。在正常固件按 F3，只有 `0:/ACBENCH.TMP` 的 `f_write` 期间、源地址完整落在测速缓冲区内的直接扇区且已启用 DS DMA 时，才通过 DMA 发送 512 B 载荷。使用独立 TX 快照和 RX 丢弃缓冲；读传输每次重新选择全 FF 源。命令、令牌、CRC16 字节、数据响应、Busy、CMD13 仍轮询。文件系统元数据、拍照等写入不启用 DMA。`write=POLL` 指常规写入，以各轮 `NAND DMA write blocks=8192/8192` 确认实际覆盖；检查 8 轮 `CRC32 ... MATCH` 和 `0: done`。不代表已验证断电持久性。旧版 F3 只检查扇区偏移标记；新旧版本写入准备、校验及重开流程不同。

**F3 写 DMA 首测（17:46:32–17:47:18，先算 CRC16 再启动 TX）**：8 轮均为 `8192/8192`，共写入并回读 32 MiB，8 次 CRC32 均 MATCH，`0: done`。4/16/32/64/128/256 KiB、128 KiB 每 MiB 同步、128 KiB 连续预分配的含同步写速依次为 1176/1324/1324/1325/1300/1325/1251/1324 KiB/s，读速为 1898（4 KiB）和 2073（其余）KiB/s。16 KiB 相比前轮轮询写入 1176 KiB/s 提高 12.6%，单次写 p95 从 23.34 降到 17.94 ms，但最大值从 44.13 增至 58.47 ms。每轮 CMD25 已覆盖全部文件数据；这些结果不能证明 DMA CMD24 或元数据写入可靠。

**F3 TX-overlap**：只改变 CRC16 计算时机，启动 SPI 后 CPU 与 TX DMA 同时读取同一份只读快照，等待 SPI 及两个 DMA 通道完成再发送 CRC16。继续核对 `NAND DMA write blocks=8192/8192 CRC16=TX-overlap` 和完整文件 CRC32。

**F3 TX-overlap 实测（17:52:50–17:53:35）**：8 轮各 8192 个 DMA 写扇区，合计写入、回读各 32 MiB，8 次全文件 CRC32 MATCH，`0: done`。以下均为 KiB/s；首两列写速含同步，`raw` 仅计 `f_write`。

| 块大小与策略 | 先算 CRC16 再 DMA | TX-overlap | TX-overlap raw | 读 |
|---|---:|---:|---:|---:|
| 4 KiB | 1176 | 1209 | 1216 | 1898 |
| 16 KiB | 1324 | 1393 | 1400 | 2073 |
| 32 KiB | 1324 | 1395 | 1401 | 2074 |
| 64 KiB | 1325 | 1395 | 1402 | 2073 |
| 128 KiB | 1300 | 1368 | 1375 | 2073 |
| 256 KiB | 1325 | 1346 | 1352 | 2073 |
| 128 KiB，每 MiB 同步 | 1251 | 1316 | 1339 | 2073 |
| 128 KiB，连续预分配 | 1324 | 1314 | 1318 | 2072 |

16 KiB 含同步比前版 DMA 快 5.2%，比轮询快 18.5%；单次写平均 12.021 → 11.420 ms，但 p95/p99 从 17.938/24.906 升至 21.219/33.906 ms。连续预分配轮数据 Busy 累计 896 → 1078 ms，不能仅凭一轮判断预分配收益。此轮仍仅验证 F3 直接多扇区数据写入，未验证 CMD24 DMA、相机并发或断电持久性。

**首轮实板结果**（原始串口记录，两盘各 8 轮均 `done`）。读写单位 KiB/s，写入含同步；最大耗时单位 ms，仅统计单次 `f_write`，不含 `f_sync`。两盘分两次启动测试，TF 为 4-bit SDIO 20 MHz；日志仅在第二次启动记录了 NAND 24.5 MHz 读探测失败、降至 16.33 MHz，不能据此确定第一轮 NAND 测速时钟。

| 块大小与策略 | NAND 写 | NAND 读 | NAND 最大耗时 | TF 写 | TF 读 | TF 最大耗时 |
|---|---:|---:|---:|---:|---:|---:|
| 4 KiB | 847 | 708 | 70.13 | 6037 | 8435 | 12.06 |
| 16 KiB | 957 | 709 | 30.44 | 6140 | 8402 | 13.38 |
| 32 KiB | 957 | 709 | 45.59 | 5460 | 8354 | 59.78 |
| 64 KiB | 942 | 709 | 150.44 | 5177 | 8339 | 26.47 |
| 128 KiB | 957 | 709 | 143.44 | 5171 | 8361 | 36.91 |
| 256 KiB | 957 | 709 | 276.06 | 5132 | 8347 | 63.56 |
| 128 KiB，每 MiB 同步 | 953 | 709 | 143.31 | 4774 | 8360 | 68.56 |
| 128 KiB，连续预分配 | 928 | 708 | 295.53 | 6269 | 8347 | 23.19 |

按上述单帧样本估算，录像和连续回读均需约 823 KiB/s，板载盘写入余量小且读取不足。建议先在 TF 上以 16 KiB 自然增长写入验证录像，再对照连续预分配；本轮最长单次 TF 同步 48 ms，不代表长期上限。

**驱动强度 1 档复测**（启动 `serial.log`、测速 `serial2.log`，两盘各 8 轮均 `done`）。SDK 初始化后，板载 SPI1 GPIO2–5 驱动寄存器回读 `1000 → 1111`，外置 SDIO GPIO14–19 `333333 → 111111`；仅影响输出驱动，MISO 仍为输入。此次板载盘首次探测即通过 24.5 MHz，TF 为 4-bit 20 MHz。保留自动降频，单次启动不代表所有板卡都能稳定通过。两路时钟串阻均为锡直连，示波器使用 10X 探头并就近接地，避免 1X 电容负载与长地线引入测量误差。

| 块大小与策略 | NAND 写 KiB/s | NAND 读 KiB/s | NAND 最大写 ms | TF 写 KiB/s | TF 读 KiB/s | TF 最大写 ms |
|---|---:|---:|---:|---:|---:|---:|
| 4 KiB | 1050 | 835 | 71.63 | 6036 | 8424 | 12.25 |
| 16 KiB | 1207 | 836 | 25.63 | 5482 | 8373 | 85.69 |
| 32 KiB | 1207 | 836 | 37.16 | 6148 | 8346 | 16.88 |
| 64 KiB | 1183 | 836 | 128.03 | 6176 | 8308 | 21.75 |
| 128 KiB | 1207 | 836 | 114.91 | 6185 | 8370 | 33.38 |
| 256 KiB | 1207 | 836 | 219.84 | 4079 | 8369 | 91.59 |
| 128 KiB，每 MiB 同步 | 1202 | 836 | 114.84 | 5526 | 8344 | 32.38 |
| 128 KiB，连续预分配 | 1164 | 836 | 255.13 | 6270 | 8354 | 23.50 |

此轮板载读取仍为逐扇区 CMD17，836 KiB/s 作为后续多块读取对照基准。新固件按 F3 复测时核对 `CMD17/18`（两类读命令尝试次数）和 `read_multi_blocks`（CMD18 通过 CRC 的扇区数）；每轮 4 MiB 文件含 8192 个数据扇区，另有文件系统元数据读取。最长单次同步 NAND 4.782 ms、TF 28.781 ms。

**CMD18 板载复测**（`serial3.log`）：F3 全部 8 轮完成，每轮 `read_multi_blocks=8192`，累计 32 MiB 数据通过逐扇区 CRC16 校验，未见 CMD12 失败或回退。4 KiB 轮读取 1526 KiB/s，`CMD17/18=3/1024`；其余 7 轮均为 1628 KiB/s，`CMD17/18=3/512`，平均每次 CMD18 读取 16 扇区。最佳读取较 CMD17 基准 836 KiB/s 提高 94.7%，最佳写入仍为 1207 KiB/s。最长单次写入 255.50 ms、同步 63.437 ms。本次日志未包含启动选频信息。

**正式应用 DS + DMA 流水线改版后板载复测**（17:23:38–17:24:22，未含启动选频、DMA 分配及版本日志）：`0:` 全部 8 轮 `done`，每轮写入并回读 4 MiB，累计各 32 MiB。每轮 `read_multi_blocks=8192`，读路径校验线上 CRC16，`f_read` 计时外核对每扇区开头的 4 字节偏移标记，不是整文件 CRC32。写速含同步，最大写耗时指单次 `f_write`。

| 块大小与策略 | 写 KiB/s | 读 KiB/s | 最大写 ms |
|---|---:|---:|---:|
| 4 KiB | 1040 | 1896 | 72.94 |
| 16 KiB | 1176 | 2071 | 44.13 |
| 32 KiB | 1175 | 2070 | 55.88 |
| 64 KiB | 1156 | 2070 | 161.63 |
| 128 KiB | 1176 | 2070 | 150.16 |
| 256 KiB | 1176 | 2070 | 254.78 |
| 128 KiB，每 MiB 同步 | 1100 | 2070 | 217.53 |
| 128 KiB，连续预分配 | 1166 | 2070 | 219.03 |

4 KiB 轮 `CMD17/18=3/1024`，其余 `3/512`，即每条 CMD18 平均读 8 和 16 扇区。16 KiB 轮比历史 CMD18 同档 1628 KiB/s 快 27.2%；更大的请求未带来明显吞吐收益。与只读诊断的地址范围、校验和计时方式不同，不直接横比。

两路选频自测只回读扇区，不写测试数据。开机 `Hardware check` 在存储状态旁显示本次探测后选定的读写时钟；未插卡或未通过试速时不显示频率。TF 热插入时会重新选档，串口会记录失败降档与最终时钟。界面显示由驱动配置换算的标称总线时钟，不等于文件写入速度；上板可分别在 GPIO2 和 GPIO14 测实际波形。

AP 在硬件检测页挂载 `0:`，检测开机时是否插入 TF（插入则尝试挂载 `1:`），随后启动独立任务监测 `1:`。开机时每 20 ms 采样 GPIO8；运行时通过 GPIO8 电平中断唤醒监测任务，按当前卡状态交替监听高、低电平，稳定至少 50 ms 才确认卡状态。正常空闲时任务阻塞，仅中断配置失败时回退到轮询；开机检测时如遇插拔，检测页显示 `Detect unstable`，交由监测任务继续处理。运行中发现插拔时：插卡初始化 SDIO 并挂载，拔卡注销卷并关闭卡驱动。支持 FAT12/16/32、exFAT 和 UTF-8 长文件名；挂载探测不写盘，也不使用 BK7258 的启动 NOR。只有在 TF 卡返回 `FR_NO_FILESYSTEM`、且读盘和同步成功时才提供格式化；其他 I/O 错误不会触发格式化。日志标签为 `AtomCam storage`，串口 115200：无卡开机打印 `TF card not inserted`，插卡打印 `TF card inserted` 和挂载结果，拔卡打印 `TF card removed`；已挂载时还会打印 `1: unmounted (FatFs)`。两路检测彼此独立；进入应用要求板载卷可用。

**格式化会清空 TF 卡。** 对确认可清空的测试卡，进入 `Settings`，选 `External`，按 F1 查看警告，再按右键确认；左键取消。设备会在后台格式化 `1:` 并重新挂载，串口显示 `TF format complete; 1: ready` 后即可拍照。格式化期间不要拔卡。已挂载的 TF 卡不会出现此操作，板载 `0:` 不会被格式化。

AP 存储任务可包含 `storage.h`，在 `atomcam_storage_acquire()` 成功和 `atomcam_storage_release()` 之间用 `0:/...`、`1:/...` 调用 FatFs API；不是 POSIX VFS 路径。Files 和 Gallery 使用两路卷，配置保存在 `0:/app_config.txt`。拔卡会让旧文件句柄失效，重插后需重新打开；不要在写入期间拔卡，等相机显示 `Saved` 后再取卡。本机未提供实时时钟，新文件使用固定日期。

上板测试无卡开机后运行中插入、拔出、再次插入已知正常的 FAT32 或 exFAT TF 卡，核对 `1:` 的挂载/卸载日志和 `0:` 不受影响；再用有备份的测试介质验证读写及重新插入后回读。U5 网表为 ABA，当前协议按同系列 ABB 资料适配，请核对实装。若 U5 CMD0 无响应，测 2.8 V 供电及 GPIO2–5 波形并完整断电重试；若 U6 始终报缺卡，检查 GPIO8 极性和卡座电源。

### 板载 SD NAND 高频只读诊断（实验固件，默认关闭）

仅在有备份、可用 UART 恢复的板上测试。`ATOMCAM_NAND_READ_DIAG=1` 与 `ATOMCAM_SPI1_SCOPE=1` 互斥。诊断不启动 UI、不挂载 FatFs、不发扇区写入或擦除命令；会通过 CMD6 切换易失的速度模式。仅发布 UART 镜像。以下命令在 `embed/` 下执行：

```sh
ATOMCAM_NAND_READ_DIAG=1 ./build_bk7258.sh
./build_bk7258.sh                    # 恢复默认构建，保留诊断镜像
./flash_bk7258.sh --image build/nand-read-diag.bin
# 测完后用 ./flash_bk7258.sh 烧回普通固件，断电再上电
```

上电自动跑一轮，串口筛选 `NAND-RO`。只读固件跳过 UI，首次实板启动在 AP 约 515 ms 时收到最后一次 CMD0 R1=`0x03`，未进入高速测试。为区分启动时序和持续异常，保留首次早探测；若初始化失败且 SPI 无故障、CS 输出高，分别等待 900、500 ms 后再完整初始化，最多 3 轮。每轮最多 5 次 CMD0，逐次打印 R1、SPI 故障标志、结束后 CS 输出、时钟源与分频；仍只接受 `0x01`。晶振低速 CMD17 建立覆盖首尾的 8 组 × 4 扇区参考数据。先测默认速度 24.576 MHz，再在 6.5 MHz 通过 CMD6 查询并切换 High Speed（功能组 1）。切换后先保持 6.5 MHz 重读 LBA 3、0，再用与默认模式相同的 24.576 MHz 做高速模式对照；对照通过才按 30、32、36、40 MHz 升序读测。每档后回到 6.5 MHz 重读 LBA 3、0。失败的 CMD17 打印 R1 轮询字节（未采集位置补 FF，不额外打时钟）。最后通过 CMD6 恢复 Default Speed 并复测 24.576 MHz。若 CMD6 不支持或未确认，绝不强行提频；流状态不明、SPI 超时或低速复核失败即停止，此时应断电再上电。

**SPI1 全双工 DMA 对照**：每档依次运行 `POLL`、`DMA`、`FAST`、`BURST`，前一组通过才运行下一组，每组使用相同种子、地址和参考数据。每组 64 轮，每轮一次伪随机 CMD17 和一次 4 扇区 CMD18（CMD12 停流），逐块检查 CRC16，再与参考数据逐字节比较。组内首错即停，不用轮询重读掩盖 DMA 错误。每组完整通过为 `CMD17=64 CMD18_blocks=256`，共 160 KiB；`CRC`、`SPI_timeout`、`mismatch` 分别为数据 CRC、SPI 传输超时、参考数据不符计数。`HS passed=4/4` 要求四档的四种路径均通过。`KiB/s` 是包含计时、软件校验及调度的混合读取速度，不是总线时钟。通过不代表写入稳定或可直接更改正常固件选频。

DMA 仅用于 CMD17/18 的 512 B 载荷（BURST 可能先轮询读出前 32 B）。TX 固定源发 `FF`，RX 直接写入 32 字节对齐缓冲区；先启动 RX，再启动 TX，等两通道及 SPI TX 完成，传输超时 25 ms。命令、令牌、CRC 和 6.5 MHz 复核仍使用轮询。1 bit 补偿跨令牌、数据和 CRC 保留前一原始字节。`avg_us/block` 是每块平均微秒：`token` 等令牌，`payload` 包含搬运和补偿，`dma_align` 是其中 DMA 后单独补偿的耗时（轮询为内联补偿，不单列），`crc_rx_calc` 包含接收 CRC 和计算，`total` 还包括命令、比对和调度。不要把 `dma_align` 再加到 `payload` 上。若报 `DMA failed`，保留 SPI status、TX/RX remaining 和首错 LBA。

**首版 DMA 实测（`98fa3b1-dirty_20261227-162119`）**：先断电启动再复位，两轮 28 组共 4480 KiB 均通过，CRC、超时和数据不符均为 0。冷启动无补偿的 24.576 MHz 为 POLL/DMA 492/653 KiB/s。两轮 HS 24.576、30、32、36、40 MHz 分别为 478/586、482/616、486/623、486/633、486/643 KiB/s。40 MHz DMA 每块 777 μs，其中令牌 230–231、载荷 241（含补偿 91）、CRC 接收与计算 224–225 μs。此为混合读测，不能把令牌轮询用时全部归因于 NAND 内部延迟。

**FAST 对照**：与 DMA 使用相同搬运路径；用 256 项 CRC16 表，在一次遍历内完成可选的 1 bit 补偿及 CRC 计算。FAST 的 `payload` 不包含补偿，`dma_align=0` 表示不单独计时，补偿计入 `crc_rx_calc`；横向比较请看 `payload + crc_rx_calc` 和 `total`。原 POLL、DMA 保留半字节查表 CRC，所有组均核对线上 CRC 和参考内容。

**FAST 实测（`98fa3b1-dirty_20261227-162700`）**：先断电启动再复位，两轮 42 组共 6720 KiB 均通过。冷启动 24.576 MHz 无补偿 FAST 748 KiB/s；两轮 HS 24.576、30、32、36、40 MHz 分别为 687、738、752、766、781 KiB/s。40 MHz FAST 每块 639 μs，令牌 231–232、载荷 146、补偿及 CRC 接收与计算 185 μs。同版 POLL 为 486，DMA 为 613–616 KiB/s；原 DMA 独立补偿耗时由上版约 91 增至 127–128 μs，原因未确认，跨版本比较需注明基线。

**BURST 对照**：沿用 FAST 校验，按 16 B 一批读取令牌，遇第一个非 FF 字节即判定，不跳过错误令牌。令牌之后的原始字节保留，若有预读则轮询补齐到 32 B 再 DMA 480 B，否则 DMA 512 B。FAST 和 BURST 分别统计 CMD17、CMD18 首块和续块的平均 `token_us` 与令牌前 `idle_B`。BURST 令牌计时包含同批预读，比较总耗时而非仅看令牌耗时。

**BURST 冷启动实测（`98fa3b1-dirty_20261227-163550`）**：28 组 4480 KiB 全通过，40 MHz FAST/BURST 为 781/755 KiB/s。CMD17、CMD18 首块、续块的令牌等待分别为 FAST 559/553/15 μs、BURST 568/560/22 μs；对应等待字节数 88/87/1 和 378/372/1。批量轮询增加了首块前发送的空闲字节，未缩短等待。已有数据仅覆盖每次 CMD18 的前三个续块，不能外推到长串流。

**SEQ 连续读**：24.576 MHz（BOOT、HS、POST-DS）与 40 MHz 在混合测试通过后另测 FAST 连续读，失败也计入本档失败。`depth=1` 用 CMD17，4/8/16/32 用一条 CMD18 读相应数量的扇区再 CMD12，每块仍单独 DMA。各深度均顺序读取 LBA 0–31 共 8 遍（256 块，128 KiB），核对线上 CRC16 和 XTAL CMD17 参考数据。计时包括命令、停流和比对，不含组间延迟；`first_token`/`next_token` 分别为首块和续块平均等待微秒，单块组 `next_token=0` 表示不适用。SEQ 为重复小窗口顺序读，不能和随机混合速度直接比较，也不能代替大文件测试。

**SEQ 冷启动实测（`98fa3b1-dirty_20261227-164139`）**：28 组混合和 20 组连续读取全部通过，累计 7040 KiB，CRC、超时和比对错误均为零。单位 KiB/s：

| 阶段 | depth=1 | 4 | 8 | 16 | 32 |
|---|---:|---:|---:|---:|---:|
| BOOT 24.576 MHz（无补偿） | 665 | 976 | 1073 | 1128 | 1157 |
| HS 24.576 MHz | 622 | 886 | 965 | 1010 | 1033 |
| HS 40 MHz | 695 | 1040 | 1149 | 1212 | 1248 |
| POST-DS 24.576 MHz | 622 | 886 | 965 | 1009 | 1033 |

40 MHz、32 扇区每块平均 400 μs，DMA 146、位补偿及 CRC 183 μs，首块令牌 297、续块令牌 16 μs。混合 FAST 同频首块令牌 554 μs，不应假定固定首块延迟。

**PIPE 流水线对照**：在 SEQ 后以相同范围和次数测试 4/8/16/32 块 CMD18。保存每块令牌的原始进位，立即用载荷末字节衔接线上 CRC；下一块 DMA 启动后用独立进位处理上一块，批末单独校验尾块，再 CMD12。`checks during_DMA` 计启动下一块 DMA 后发起的校验次数，不代表校验全部被 DMA 时间覆盖；`final` 是尾块校验次数。depth=32 应为 248+8。`dma_and_prev_crc` 包含与传输重叠的处理及等待，`trailer` 不含尾块校验，比较两种实现以 `total` 和 KiB/s 为准。

**PIPE 冷启动实测（`98fa3b1-dirty_20261227-164737`）**：28 组混合、20 组 SEQ、16 组 PIPE 全部通过，累计 9088 KiB（含重复读取），CRC、超时、比对错误均为 0。各深度校验次数均符合预期。下表为同版固件读速（KiB/s）。

| 阶段 | PIPE 4 | PIPE 8 | PIPE 16 | PIPE 32 | SEQ 32 | PIPE 32 增益 |
|---|---:|---:|---:|---:|---:|---:|
| BOOT 24.576 MHz（无补偿） | 1184 | 1386 | 1513 | 1586 | 1156 | +37.2% |
| HS 24.576 MHz | 1144 | 1359 | 1497 | 1579 | 1033 | +52.9% |
| HS 40 MHz | 1292 | 1535 | 1694 | 1787 | 1245 | +43.5% |
| POST-DS 24.576 MHz | 1144 | 1359 | 1497 | 1577 | 1032 | +52.8% |

40 MHz、32 扇区每块总耗时从 401 降到 279 μs；PIPE 比冷启动 24.576 MHz PIPE 快 12.7%。同为 24.576 MHz，切换 HS 前后 PIPE 只差 7 KiB/s。最终 `POST-DS phase=SHIFTED`，普通固件使用前仍需断电。该测试只覆盖 LBA 0–31 重复顺序读；正式选频前需验证跨窗口持续读取、相机并发及共享 APLL 影响，不能推断写入速度。

**实板记录（`b08376b-dirty_20261227-151755`，旧版高频优先）**：直接复位时 3 轮共 15 次 CMD0（423～2025 ms）均为 `R1=0x03`，`SPI_fault=0 CS=1 SRC=0 DIV=52`。拔电重启后以 13 MHz 识别 985088 扇区，默认模式 24.576 MHz 通过 64 次 CMD17、256 个 CMD18 数据块，525 KiB/s，CRC、SPI 超时、比对错误均为 0。CMD6 查询及切换均返回 `support=0x03 selected=1 ver=0`。随后 40 MHz 第一次 CMD17（LBA 3）返回 `R1=0x01`，未收到有效数据块；6.5 MHz 复核第 0 扇区报 `token=0x00` 后停止。未测到其他高速档。不能由此断定 40 MHz 是唯一原因，也不能确认热复位异常的根因。建议烧录后完全断电再上电。

**断电复测（升频版）**：默认 24.576 MHz 再次通过（525 KiB/s），CMD6 两次均返回 `support=0x03 selected=1`，未提频即在 6.5 MHz 的 LBA 3 首条 CMD17 读到 `FE 01`，后 6 个 FF 为日志填充。正常 `FF 00 FE` 若少一位前导 1，按字节观察也会以 `FE 01` 开头。尚不能确认偏移或失锁。

**原始帧复测（`b08376b-dirty_20261227-152904`）**：同为 6.5 MHz、LBA 3，DS 前缀 `FF 00 FF`、`R1_bit=8`，HS 前缀 `FE 01 FF`、`R1_bit=7`。按首个零位对齐后，两者 R1 均为 00，令牌 FE，整扇区与参考数据一致，计算和线上 CRC16 均为 0000。这一帧的 HS 响应相对 DS 提前 1 bit，尚不能确认硬件原因或其他频点表现。

新版在 CMD6 前后以 6.5 MHz 对 LBA 3 和 LBA 0 各抓取 2048 字节。`R1_bit` 是命令结束至第一个零位的前导 1 个数。BOOT、HS 两个阶段均须通过 R1、令牌、CRC16、参考扇区比对且同一阶段两帧相位一致。BOOT 相位还须与初始化时识别的相位一致。若相位为 7 且 LBA 0 非单一字节填充，仅在诊断接收期间将前一原始字节最低位接到当前字节右移后的最高位。每条命令重新初始化，跨 FIFO、数据令牌、CRC 和 CMD18 块保持连续，CMD12 包含填充字节。相位为 0 不补偿；其他情况停止。CMD6 选回功能 0 后先禁用补偿，在 6.5 MHz 重新对 LBA 3、0 抓取原始帧（`POST-DS`），按相同规则独立选择补偿再复测 24.576 MHz。`final reference=PASS` 仅代表读取通过，若 `POST-DS phase=SHIFTED` 则未恢复开机时的字节对齐，使用普通固件前须完全断电。CMD0 另记录最后两个原始响应字节，只有完整轮询恰为 `FE 03` 才试用 1 bit 补偿重发 CMD0；第二次必须仍为 `FE 03` 且解码为 `01`，随后 CMD8 必须返回 IDLE 和正确的电压、回显。普通 `FF 03` 仍拒绝。主机解码测试见 `tests/nand_diag_frame_test.c`。

**双扇区补偿复测（`b08376b-dirty_20261227-153541`）**：6.5 MHz 下 LBA 3、0 在 DS 的 `R1_bit=8`，在 HS 均为 7，整块匹配，CRC16 分别为 `0000`、`F9F4`。启用 1 bit 补偿后，以下各档均通过 64 次 CMD17、256 个 CMD18 数据块，CRC、SPI 超时、比对错误均为 0，高速各档后的 6.5 MHz 复核均通过。

| 模式 | 目标 SCK（MHz） | 混合读取（KiB/s） |
|---|---:|---:|
| DS | 24.576 | 464 |
| HS | 24.576 | 453 |
| HS | 30 | 458 |
| HS | 32 | 460 |
| HS | 36 | 460 |
| HS | 40 | 460 |

CMD6 切回功能 0 返回 `selected=0`，旧版立即关闭补偿，24.576 MHz 首条 CMD17 再现 `FE 01`，恢复对照失败。该日志没有切回后的整帧，不能仅凭前缀断定相位或卡的实际模式。此轮 40 MHz 对 HS 24.576 MHz 的混合吞吐提升约 1.5%，未超出本轮 DS 基准，未验证写入或长期可靠性。

**冷启动及热复位对照（`b08376b-dirty_20261227-154017`）**：冷启动 CMD0 `FF 01`。高速四档再度通过；切回功能 0 后 6.5 MHz 下 LBA 3、0 均为 `R1_bit=7`，对应 CRC `0000`、`F9F4` 且数据匹配。保持 1 bit 补偿后 24.576 MHz 最终对照通过（453 KiB/s），但未恢复冷启动字节相位。随后不断电复位，250 kHz 下 15 次 CMD0 均为 `FE 03`，与 `FF 01` 提前一位吻合。仅凭相位不能判断 NAND 内部模式，普通相机固件仍需彻底断电后再启动。

**启动补偿验证（`b08376b-dirty_20261227-154729`）**：同一块板依次执行两次不断电复位、一次断电重启。两次复位均先读到 `FE 03`，补偿重发 CMD0 后原始字节仍为 `FE 03`、解码 `R1=01`；断电后首次 CMD0 为 `FF 01`，无需补偿。三次 CMD8 均为 `R1=01 R7=000001AA`，LBA 3、0 的 BOOT 相位与初始化判断一致。

| 启动 | BOOT / HS / POST-DS 补偿（bit） | 初始 24.576 | HS 24.576 / 30 / 32 / 36 / 40 | 最终 24.576（速度均为 KiB/s） |
|---|---|---:|---|---:|
| 复位 1 | 1 / 1 / 1 | 453 | 453 / 458 / 460 / 460 / 460 | 453 |
| 复位 2 | 1 / 1 / 1 | 453 | 453 / 458 / 460 / 460 / 460 | 453 |
| 断电重启 | 0 / 1 / 1 | 465 | 453 / 458 / 460 / 460 / 460 | 453 |

三轮均 `HS passed=4/4 final reference=PASS POST-DS phase=SHIFTED`。21 组完整读测累计 3360 KiB（重复读取相同参考窗口，不含探测），CRC、SPI 超时、数据不符均为 0。诊断固件能识别并补偿热复位残留相位，并未让 NAND 恢复冷启动相位。32～40 MHz 混合读取速度持平；后续可保持同一测试负载比较轮询和全双工 DMA，另测连续读。尚未验证写入或长期稳定性。

### SPI1 示波器扫频（实验固件，默认关闭）

在 `embed/` 下执行以下命令。仅限可通过 UART 恢复的测试板；诊断程序代替相机 UI，不提供 USB OTA，不挂载卷，也不发 NAND 命令。SDK 仍会覆盖构建目录的默认 `all-app.bin`，所以先重新构建普通固件，再明确指定诊断镜像烧录：

```sh
ATOMCAM_SPI1_SCOPE=1 ./build_bk7258.sh
./build_bk7258.sh                    # 恢复默认构建，保留独立的诊断镜像
./flash_bk7258.sh --image build/spi1-scope.bin
# 测完后用 ./flash_bk7258.sh 经 UART 恢复普通固件
```

复位后从第 1 档开始持续输出，**每按一次快门 BTN（GPIO51）切到下一档，第 16 档再按回到第 1 档**。不自动换档；按下、松开均消抖 25 ms，长按不连跳，开机时已按住须先松开。每 5 秒以及切档时输出本段 DMA 统计。GPIO3（CS）保持高电平，GPIO2（SCK）各档使用 APLL（SRC=1）。切档前等待当前 DMA 突发完成，再临时切到 XTAL 重新校准 APLL。

| 当前档位 | 目标 SCK（MHz） | 用途 |
|---|---|---|
| #1 | 24.576 | SDK 98.304 MHz 参考，DIV=2 |
| #2 | 28 | 已观察到异常的对照档，不用于 NAND 通信 |
| #3～5 | 28.5、29、29.5 | 以 0.5 MHz 步进细测边界 |
| #6～16 | 30、31、32、33、34、35、36、37、38、39、40 | 以 1 MHz 步进检查至手册上限 |

当前诊断固件只发送，使用单次 DMA 重复读取固定的全 1 数据，写入 SPI1 TX FIFO。每批 4092 字节（12 位 SPI 长度字段内最大的 4 字节倍数），等待 DMA 和 SPI TX 均完成后再启动下一批。约每 100 ms 让出 CPU 一次。`avg_us/4092B` 和 `payload_kbps` 统计批内耗时和有效位速率，包括启动及轮询开销，不含主动休眠；不等于物理 SCK。

第 2～16 档采用 DIV=1，校准字是按 SDK 两点外推的实验值，可能无法锁定或超出 40 MHz，并非官方保证。串口 `target` 不是实测值，`CAL/CFG/DIV` 仅为寄存器回读。用 10X 探头、短地线，在 DMA 长突发**内部**量相邻上升沿周期（40 MHz 对应 25 ns），不要把软件间隙算进周期。传输超时、CS 输出低或 CAL/DIV 不符则中止。故障中止后停止输出，尝试恢复原 APLL 配置，复位可重测。此测试不验证 NAND 高速读写能力。

#### 上一版 12 档 TX DMA 实板记录（档号不同于当前固件）

用示波器光标手动量单周期，不是自动频率计。旧 #10（28 MHz，CAL `0x85627627`）三次为 34、55.87、29.24 MHz；旧 #11（26 MHz，CAL `0x85000000`）为 49.2、31.6、36.5 MHz。两档在固定上升沿触发阈值时，后续下降沿最早和最晚相差约 9.5 ns；固定下降沿触发阈值时，后续上升沿也相差约 9.5 ns。其余档位（含 30、32、36、40 MHz）本次观察稳定且与目标相符。旧 #10 对应当前 #2，旧 #11 不再测试。

这是相反边沿的时间分布跨度，不是边沿斜率、完整周期抖动或 APLL 失锁的直接证据。下一轮同一阈值下分别记录相邻同向沿周期 T、高电平宽度及低电平宽度的最小/最大值，保持采样率与观察时长一致，比较 #2～6。未确认连续稳定区间，也未验证 NAND 高频读写；正常固件选频不变。

#### 旧版 SPI1 轮询扫频实板记录（非 DMA，构建 `d4e14c7-dirty_20261227-134045`）

12 档均完成，未报告传输超时或 SRC/CAL/DIV 回读不符。下表频率是**目标值，不是实测 SCK**。每批 1024 字节，分 32 次突发；耗时为串口 `avg_us/1024B`，不含批间 RTOS 延时。

| 档位 | 源 / DIV | 目标 MHz | μs/批 | 约 5 秒内批数 |
|---:|---|---:|---:|---:|
| 1 | XTAL / 4 | 3.25 | 3593 | 1250 |
| 2 | XTAL / 1 | 13 | 1219 | 2500 |
| 3 | APLL / 6 | 8.192 | 1671 | 2500 |
| 4 | APLL / 2 | 24.576 | 836 | 4999 |
| 5 | APLL / 2 | 22.5792 | 875 | 4996 |
| 6 | APLL / 1 | 40 | 750 | 4999 |
| 7 | APLL / 1 | 36 | 750 | 4999 |
| 8 | APLL / 1 | 32 | 764 | 4999 |
| 9 | APLL / 1 | 30 | 781 | 4999 |
| 10 | APLL / 1 | 28 | 771 | 4999 |
| 11 | APLL / 1 | 26 | 771 | 4999 |
| 12 | APLL / 2 | 24.576 | 834 | 4999 |

- **约 8.1 MHz 的可能来源**：高速档 `4999 × 1024 × 8 / 5 ≈ 8.190 MHz`，与此前示波器读数接近。长窗口计数会把 FIFO 间隙和批间延时算进去。此解释尚未用突发内周期确认，也不能解释低速档若同样显示 8.1 MHz 的情况（前 3 档平均应约为 2.048、4.096、4.096 MHz）。
- **分频影响传输耗时**：第 3→4 档保持 APLL 校准字 `0x8973CA6F`，只把 DIV 从 6 改为 2，耗时从 1671 降到 836 μs。第 12 档回到相同参考配置为 834 μs。第 6 档相对第 4 档的批内吞吐量仅提高约 11.5%，且 26～40 MHz 耗时并不严格单调，不能反推出 APLL 锁定范围或确认 40 MHz 已实现。
- **后续对照**：仅发送 DMA 长突发的手动测量见上方 12 档实板记录。CS 始终保持高电平，本次未验证 NAND 高速模式或读写稳定性，不调整正常固件选频策略。

## USB 虚拟串口日志（CDC-ACM）

普通固件在硬件检测完成后枚举为 `1209:0002` 复合设备：接口 0 仍是 HID 控制，接口 1、2 是 CDC-ACM。用 Type-C 数据线连接即可，不用按键切换模式。Linux 先用 `ls -l /dev/serial/by-id/` 确认 AtomCam 对应的 `ttyACM*`，再打开串口，例如：

```sh
python3 -m serial.tools.miniterm /dev/ttyACM4 115200  # 端口按实际替换；Ctrl+] 退出
```

- H1 UART0 保持 115200 和原有 CLI、下载功能。USB 只输出日志，主机需拉高 DTR（一般串口工具打开时自动设置），改波特率不会改变 UART，写入的数据会被丢弃。可同时监听 H1 与 USB，按快门进入 Home、拍照或插拔 TF，对照两路日志，并用 `./embed/ota_bk7258.sh --info` 验证 HID 仍可用。
- CP 在 UART 发送入口将本核和 AP 转发的日志写入 8 KiB 环形缓冲，AP 通过空闲的 `MB_CHNL_UART1` 获取地址。打开串口后补发尚未读取的近期日志；未连接、主机读取慢或 UI 忙时，旧内容可能被覆盖，不阻塞 UART。Bootloader 及绕过 Shell 的直接串口输出不镜像。
- F5 U 盘、远程存储/升级和 F2 HS Bench 使用独立 USB 模式，切换时串口会断开，恢复 HID 后需重新打开。诊断固件和完整启动、升级过程仍请看 H1。

**实板验证**（`2b40eb1-dirty_20261229-222238`）：Linux 下 HID 和 CDC-ACM 均以 480M 枚举。首次打开收到 2676 字节、43 行，包含 CP `Requesting AP boot`、AP `READY` 和 `Hardware checks complete`；同期 27 次 HID 版本/状态读取均通过。反复开关串口、切换 DTR 和 9600/115200 共 10 轮，未重复发送启动日志，写入测试字符串无回显。远程单盘存储模式下 ACM 断开，安全弹出后恢复，读取到 `USB storage started` 和 `USB storage stopped`。此次未接 H1，未做 UART 同步比对或 FS 实测。

## USB HS Bench（纯内存双向测速）

板载盘就绪后，在空闲的 `Hardware check` 页按 **F2（左）**，设备从 HID 切换为 `1209:0003`（`AtomCam / HS Bench`）。不共享磁盘，不读写测试文件，不触发 OTA。接数据线，Linux 端在仓库根目录执行（仅需 Python 3 标准库，权限不足时按下文重新安装最新 udev 规则，退出后再进入测速）：

```sh
python3 embed/hs_bench.py                 # IN、OUT 各 5 秒
python3 embed/hs_bench.py --seconds 15    # 每个方向 15 秒
```

设备屏幕每 500 ms 显示当前协商速率（HS 或 FS）及 IN/OUT 实时 MiB/s，无流量时归零。主机先读（IN：设备 → PC），再写（OUT：PC → 设备），按方向输出平均 MiB/s 和 Mbit/s。使用同步 64 KiB Bulk 请求，预热不计时，检查每次传输长度及 IN 预热和最后一块的数据模式；OUT 仅接收到 RAM 后丢弃。这测的是 USB 协议栈与主机程序之间的吞吐，不是存储速度或物理层带宽。脚本结束后按 **F2** 恢复 HID；中途按 F2 会中断主机请求。F5 仍为 U 盘模式。

```sh
cc -std=c11 -Wall -Wextra -Werror -Iembed/ap -isystem ../armino/bk_avdk_smp/ap/include \
  embed/tests/usb_bench_test.c -o /tmp/atomcam-bench-test && /tmp/atomcam-bench-test
```

## USB 移动存储（开机手动进入）

- 本板没有 VBUS 检测。用 Type-C **数据线**连接电脑，在 `Hardware check` 板载盘挂载成功后按 **F5（右）**，也可先按 F5 再接线。进 Home 时保留 HID 控制和 CDC-ACM 日志，不自动共享文件；从 Home 也可由电脑发命令让设备重启进入单盘传输模式，见下文。
- 只导出已挂载的板载 SD NAND（LUN 0）和进入时已挂载的 TF（可选 LUN 1），不导出启动 NOR。**两个盘都可写**，包括 `0:/app_config.txt`；首次测试先备份，不要接受电脑的格式化提示。盘符和卷标由电脑及文件系统决定。
- 在电脑上安全弹出全部磁盘，拔线后按 **F2（左）** 结束 USB，确认重新挂载成功，再按快门进入 Home。拔线不会自动退出，不能用 F2 代替电脑安全弹出。传输时不要拔卡、换卡或断电；换 TF 请先退出再重新进入。TF 拔出一旦被采样就会锁定为无介质，直到退出。
- HID 和 MSC 均启用 USB 2.0 HS 协商，支持 FS 回退。`ap/usb_musb.c` 仅包装本项目 AP 的 SDK MUSB 设备驱动，不修改共享 SDK。`ap/usb_speed.h` 按 SETUP 时的 HSMODE 选择配置或另一速率配置；两种模式均提供 Device Qualifier。MSC Bulk 包长 HS 512 / FS 64 字节，HID 轮询周期均为 8 ms。实机用 `lsusb -t` 检查两种模式分别为 `480M`（HS）或 `12M`（FS），用 `lsusb -v -d 1209:0001` 检查 MSC 两个端点的 `wMaxPacketSize`，再用测试盘做文件读写回校。仅凭 `bcdUSB 2.00` 不能判断协商速率。
- `ap/usb_storage.c` 使用 SDK CherryUSB Device 核心，自行处理 MSC Bulk-Only/SCSI（SDK 自带 `CONFIG_USBD_MSC` 示例硬编码 SDIO，必须保持关闭）。USB 中断向队列发事件，开机 UI 任务在应用启动前独占存储锁，卸载 FatFs，处理扇区读写，退出时关闭 USB、同步并重挂。没有 Host 供电控制，不操作 F1。当前 VID/PID 和固定序列号仅用于开发，量产前需更换。
- 主机模拟测试（仓库根目录，`sdk` 指向下文所述 SDK）：

```sh
sdk=../armino/bk_avdk_smp
cc -std=c11 -Wall -Wextra -Werror -Iembed/ap -Iembed/third_party/fatfs/source \
  -isystem "$sdk/ap/include" embed/tests/usb_storage_test.c -o /tmp/atomcam-usb-test && /tmp/atomcam-usb-test
```

实板验收：分别无卡和带卡启动，确认枚举出一个和两个磁盘、容量正确；在两盘分别复制不同的测试文件，安全退出后重进并比对文件内容，再退出拍照并验证相册。检查仅接充电器按快门仍能进 Home，以及多次 F5/F2 循环。

## Linux 一键 USB OTA（开发版）

首次先通过下文所述的手动 V2 拖拽升级或 UART 安装支持 HID 的固件。旧固件不会响应电脑控制命令。使用 Type-C 数据线，先备份，保证供电；全程只连接一台 AtomCam，使用同一 USB 端口。**只连接可信电脑**：HID 命令没有身份验证，主机可要求重启、读写整个板载盘并安装固件，CRC 不是数字签名。

电脑需 Python 3、Linux hidraw、diskseq（建议内核 5.15+）、支持 renameat2 的 libc、udisks2，以及本地会话的挂载和 SG_IO 弹出权限。使用 systemd-logind 的开发机可选安装限定设备的 udev 规则（授予本地活动用户 HID、CDC-ACM 日志、HS Bench 和板载整盘读写权，勿用于不可信外设），然后重新连接一次：

```sh
sudo install -m 0644 embed/70-atomcam.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
```

从仓库根目录以普通用户执行，以下命令任选一条：

```sh
./embed/ota_bk7258.sh --info       # 查看当前版本和状态，不重启
./embed/ota_bk7258.sh --storage    # 只进入板载盘模式，使用完请安全弹出，不触发升级
./embed/ota_bk7258.sh              # 升级到当前构建（不是按文件日期猜测）
./embed/ota_bk7258.sh --build      # 编译并升级
./embed/ota_bk7258.sh --image /path/to/UPDATE_xxx.ACM
```

硬件检测页和 Home 均运行厂商 HID（1209:0002，48 字节无编号 Feature，EP0）。电脑发出目标版本后，UI 任务等待存储锁、同步磁盘，将一次性请求写入 AP EasyFlash `ac_usb_v2`，软件重启并在共享前删除标记。远程模式只导出板载 NAND（1209:0001），不导出 TF。主机检查同一物理端口、磁盘型号和 diskseq；先写临时文件，同步并回读后再改名，不覆盖已有升级包。卸载后发送 SCSI START STOP UNIT 弹出，设备确认同步并发完 CSW 后才自动退出。只有远程 OTA 且包版本与请求一致才安装；脚本等原端口 HID 报告目标版本才算成功。重启后停在 Hardware check，不恢复之前的取景状态。升级到不支持 HID 的旧固件将无法完成最后验证。

若开始升级时已经处于单盘 USB 存储模式，脚本先安全卸载、弹出原会话，等同一端口恢复 HID，再按目标版本发起新的 OTA，不直接把升级包写进普通共享会话。切换时使用 START STOP UNIT 的 CONTROL 厂商位 7，支持此命令的固件不会扫描旧会话中的包。旧版手动 F5 共享可能需要在弹出后按一次 F2；F5 同时共享 TF 和板载盘时，脚本拒绝自动断开，请先安全弹出两盘再按 F2。`--info` 和 `--storage` 遇到已共享的设备只报告状态，不影响当前传输。

出错不要直接拔线或断电。已有 `.ACM` 时先检查并移走旧包；若脚本中途退出，先在电脑安全卸载全部卷。仅卸载不是弹出；若没有收到弹出命令，设备会保持共享，不按超时强制抢回磁盘。需要取消时在确认主机已释放磁盘后按 F2（远程模式未收到弹出应答时不会安装）。手动 F5 共享仍按原 F2 退出流程处理。`--storage` 不自动执行 OTA，残留升级包请移走，防止下次手动 F5/F2 时触发。

离线验证（还需实板检查 HID 枚举、按键/取景与照片保存期间的切换、不断线重枚举、安全弹出、OTA 和版本回查）：

```sh
python3 -B embed/tests/test_atomcam_usb.py
cc -std=c11 -Wall -Wextra -Werror -Iembed/ap -Iembed/third_party/fatfs/source \
  -isystem ../armino/bk_avdk_smp/ap/include embed/tests/usb_control_test.c embed/ap/update.c \
  -o /tmp/atomcam-hid-test && /tmp/atomcam-hid-test
```

## USB 拖拽升级（开发版）

在下文的编译环境中，`make -C embed bk7258` 和 `make -C embed update` 均在 `embed/build/bk7258/embed/package/` 生成 `all-app_<版本>.bin`（UART）和 `UPDATE_<版本>.ACM`（拖拽升级），版本与检测页底部一致，例如 `dea2afb-dirty_20261226-195703`。SDK 的 `all-app.bin` 仍保留。以本次构建末尾打印的两个路径为准，历史文件可能仍在目录中。

旧布局首次必须 UART 刷写包含新分区的完整镜像。若已是 8 MiB 新布局且运行旧版手动确认固件，可用 UART，或在 `package/` 下执行 `{ printf 'AtomCam-BK7258-8M-v1\n'; cat app_pack.rbl; } > UPDATE.ACM`，用旧流程确认一次升级。不要把新版包改名为旧版。**新版退出共享即自动安装，只连接可信电脑；布局标识和 CRC32 不是签名，不防伪造或降级。**

1. 保证电池或独立供电充足。在 `Hardware check` 按 F5，只复制一个 `UPDATE_<版本>.ACM` 到**板载 SD NAND 根目录**，不是 TF 卡。保留原名和大小写。
2. 在电脑安全弹出全部卷，再断开数据线、按 F2 退出共享。板载卷重挂后自动检查并写入，无快门确认。多个匹配文件、当前版本、文件名与包头不一致或校验失败都不写入。普通开机不扫描。旧版 `UPDATE.ACM` 和 `.staged` 文件会被忽略。
3. 屏幕显示目标版本，串口 `AtomCam OTA` 报告进度。失败不主动重启；写入并回读通过后尝试将源文件追加 `.staged` 后缀（仅表示已暂存），再自动重启由 Bootloader 安装 CP 和 AP。**直到新固件启动前都不要断电。** 核对版本后可删除暂存文件。非 A/B 升级，无自动回滚保证；无法启动时用 UART 恢复完整镜像。

新版 ACM 的 64 字节头包含 21 字节 `AtomCam-BK7258-8M-v2`（含末尾 LF）、39 字节版本字符串（补零）、4 字节小端 CRC32（覆盖前 60 字节和 RBL 头 96 字节），其后为原始 `app_pack.rbl`。先检查 RBL 头、大小及包体 CRC，再分扇区擦写 OTA 区并逐块回读，最后提交 RBL 头。不会更新 Bootloader 或迁移分区。主机模拟测试（先生成升级包）：

```sh
cc -std=c11 -Wall -Wextra -Werror -O2 -Iembed/ap embed/ap/update.c embed/tests/update_test.c -o /tmp/atomcam-update-test
/tmp/atomcam-update-test "$(ls -t embed/build/bk7258/embed/package/UPDATE_*.ACM | head -1)"
```

## 本机编译

本次使用 `/home/zhujiatao/my_proj/armino/bk_avdk_smp`，SDK commit `c3b560f3b972db7bf3883edaffa3b49060a865cd`。可用 `SDK_DIR=...` 指定其他 SDK 路径。可先运行 `embed/armino_env_setup_venv.sh` 安装本地虚拟环境和工具链。以下示例从仓库根目录执行：

```sh
git submodule update --init --recursive  # 首次检出或更新子模块时
./embed/build_bk7258.sh
```

本机 CMake 4 与该 SDK 的旧链接命令不兼容；当前 SDK 副本中 `tools/build_tools/cmake/project.cmake` 已移除错误的 `>app_memory.txt` 参数。脚本自动设置工具链、调用 `make bk7258`，从链接器的 `Memory region` 输出恢复 AP/CP 的 `app_memory.txt`，日志保存为 `embed/build/bk7258.log`。每次构建（包括增量编译）由 `ap/build_id.cmake` 自动注入 Git 短哈希、可选 `-dirty` 和本地构建时间，打包脚本复用同一标识；不执行烧录。`all-app.bin` 在 `embed/build/bk7258/embed/package/`。搬迁前的构建目录 `embed/atomcam_smp/build/` 保留在本机，但其缓存路径已过期，不能用于新构建。

应用版固件已交叉编译并打包，产物为 `embed/build/bk7258/embed/package/all-app.bin`。此前版本的横屏显示已在实板确认，本版 DVP、实体按键和读写流程仍需上板验证。

## 启动 NOR 分区与迁移

以 `partitions/bk7258/auto_partitions.csv` 为准。8 MiB NOR 上 Bootloader、CP、AP 起址不变，AP 扩至 3264 KiB（扣除 CRC 后可用 3072 KiB）。OTA 移至 `0x495000`，容量 3060 KiB；`usr_config` 移至 `0x792000`，容量 60 KiB。`0x7A1000` 起预留 356 KiB，尾部 EasyFlash、RF 和网络分区不变。

**从旧 Hello 布局迁移时，先备份需要保留的旧 `usr_config`（`0x3EB000` 起 60 KiB），再通过 UART 从 `0x0` 烧录包含新 Bootloader 的完整 `all-app.bin`，不要直接用 OTA 包切换布局。** 旧 OTA 和 `usr_config` 地址已划入 AP，数据不会自动迁移。切换分区后应全量重建并核对 `package/build_summary.txt`。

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

本机 `bk_loader` 4.1.7 默认使用 v2 握手流程：先尝试 DTR/RTS，握手失败后还会尝试串口软件复位。旧固件若已关闭 UART0 RX，首次更新可能需要在 `Please reset the chip` 提示时短按复位键。待新固件启动、存储空闲且串口监听程序退出后，再次烧录，不按复位键，观察能否自动进入 `Get bus success`。`-r` 仅控制下载完成后的重启。

若要单独检查启动日志，烧录后监听启动串口（按实际端口替换），然后短按板上复位键：

```sh
PORT=/dev/serial/by-id/usb-wch.cn_WCH-Link_67148F06EBF1-if02
stty -F "$PORT" 115200 raw -echo -crtscts
timeout 20 cat "$PORT"
```

留意 CP 的 `Requesting AP boot`、AP 的 `READY: AtomCam BK7258 AP`、`ZJY280KP-IF36 320x240 landscape` 和 `Hardware checks complete`。分别在断电接入和断电移除 GC2145、开机有卡和无卡的情况下核对检测页和串口日志。确认检测页不会自动进入 Home，方向键和 F1 无法跳过，开机时按住 BTN 需松开后重新短按。短按 BTN 后应出现 `LVGL Home started (GPIO keypad)` 且状态栏仍显示 `Home`；随后逐个按 F3/F4/F2/F5 检查高亮移动；用 F1 进入 Files 和 Settings，验证两路盘的浏览、容量和设置重启后保留。回到 Home，按 BTN 进入 Camera，确认首帧方向、红蓝色块和画面稳定；短按 BTN 连续拍照，核对 Gallery 能显示 JPG 缩略图、原图和旧 BMP，并在电脑上打开 JPG 对比红蓝色块及方向；长按 BTN 返回 Home。分别用无 TF、TF 热插拔和 Internal 首选验证写入位置。检查背光、横屏文字边缘和四角是否正常；串口日志本身不代表 LCD 刷新正常。若轮廓位置正确但颜色异常，优先检查 FPC 上的 RGB565 两字节顺序和数据位；若有散点或断行，优先检查 WR 周期、数据建立/保持时间及 FPC 接触。
