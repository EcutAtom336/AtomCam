# AtomCam 界面字体

模拟器与 BK7258 共用 `app/fonts/` 下的 LVGL 4bpp 点阵字库。普通构建不需要原始字体或 Node.js。模拟器需 FreeType 开发包，固件直接链接 BK7258 SDK 的 FreeType，不需要开启 SDK 的 LVGL FreeType 插件。`app/app_font.h` 定义字号角色；创建页面用 `app_screen_create()` 继承 16px 正文字体。12/14px 使用 MiSans Medium，16px 使用 Regular，18/20px 使用 Demibold。各字号回退到同尺寸 Montserrat 以显示 LVGL 图标，主页大图标单独用 24px Montserrat。

## 获取 MiSans（仅重新生成或测试外置字体时需要）

1. 打开[小米 MiSans 官网](https://hyperos.mi.com/font/)，进入字体下载，阅读适用的许可协议，选择支持简体中文的 **MiSans**。将压缩包下载并解压到仓库外，例如 `~/Downloads/MiSans/`；如有内层压缩包，继续解压到能看到字体文件为止。
2. 选择同一发行版本的静态 TTF 目录，不要选其他语种、可变字体或 Web 字体。脚本递归取各文件名的第一个匹配项，若有多个版本，应直接指定其中一个版本的目录。以下示例按解压后的实际路径调整，在仓库根目录的同一终端执行：

```sh
font_dir="$HOME/Downloads/MiSans/MiSans/ttf"
regular="$font_dir/MiSans-Regular.ttf"
ls "$font_dir/MiSans-Medium.ttf" "$regular" "$font_dir/MiSans-Demibold.ttf"
```

**不要提交独立字体**，包括下载包、解压目录、改名的 `ui.ttf` 和转换出的外置 `ui.acf`。忽略规则不能识别任意改名或打包的内容，提交前检查 `git diff --cached --name-only`。免费商用不等于可自由再分发；转换、嵌入和发布前须核对所用版本的许可，按要求保留版权和许可声明，未获相应授权不得分发。

## 重新生成内置字体

修改中文界面字符串后，需要 Python 3、Node.js 和 npm（首次使用 npx 需下载 lv_font_conv 1.5.3）。先按[模拟器](../../sim/README.md)和[固件](../../embed/README.md)说明准备对应构建环境：

```sh
python3 tools/fonts/generate_fonts.py --font-dir "$font_dir"
cmake -S sim -B sim/build
cmake --build sim/build -j
ctest --test-dir sim/build --output-on-failure
./embed/build_bk7258.sh
```

生成器扫描 `app/` 和 `embed/ap/` 顶层 `.c`、`.h` 的 UTF-8 字符串字面量，并包含可打印 ASCII。用 `--extra '你好世界'` 预留动态文字，每次重新生成都需传入。也可以用 `--font /path/to/font.ttf` 代替 `--font-dir`，以同一份转换器支持的 TTF/OTF 生成所有字号。缺字时生成失败，不替换现有字库。检查 `git diff -- app/fonts/`，字体更新仅提交 `app/fonts/atomcam_font_{12,14,16,18,20}.c` 中的内置点阵数组及相关定义。

内置字体不依赖存储挂载。模拟器冒烟测试检查主页、设置中文字形和图标回退；更换字体后还需检查行高、长文本及真机显示。

## 外置补充字库：优先 FreeType

完整应用进入主页前优先打开 **TF 卡** `/system/fonts/ui.ttf`（真机 `1:/system/fonts/ui.ttf`，模拟器 `.ext_disk/system/fonts/ui.ttf`）。使用 TF 时，中文菜单和动态内容优先用 TF 字体，字形查询失败回退到固件 NOR Flash 内的精简 MiSans，再到 Montserrat。ASCII 和 LVGL 图标始终走内置字体。硬件检测页和 LCD-only 不自动加载外置字库。

没有 TF、未挂载、文件缺失或初始化失败时沿用板载盘 `0:` 的补字策略：依次尝试 `/system/fonts/ui.ttf`、`/system/fonts/ui.acf`，两者都不可用时仅使用内置字库。板载字库不覆盖内置菜单。每次只打开一个文件，不在两个存储卷间逐字回退。

用读卡器把可信字体复制到 TF 卡后再启动设备。运行期间拔卡，已缓存字形仍可能显示，未缓存字形需要读盘时无法再使用旧挂载的文件；超出内置字库的内容可能缺字。插卡或换卡后重新启动应用加载新字体。模拟器可执行 `mkdir -p .ext_disk/system/fonts && cp "$regular" .ext_disk/system/fonts/ui.ttf` 测试。

模拟器的板载盘是当前工作目录的 `.int_disk`。测试板载字体时先移走 `.ext_disk/system/fonts/ui.ttf`。使用可信的、含 Unicode 字符映射的可缩放字体，例：

```sh
mkdir -p .int_disk/system/fonts
cp "$regular" .int_disk/system/fonts/ui.ttf
sim/build/test_font
sim/build/lvglsim
```

真机在硬件检测页按 F5 共享板载盘，按相同目录结构复制字体，安全弹出并退出共享后进入主页。替换外置文件不需重新编译，重启后生效。不要在运行中改写字库。字体不打进 OTA 包。仅使用可信字体，发布前核对授权。

`app/font_freetype.c` 用 FreeType 自定义流读取首个 face，按需渲染 12/14/16/18/20px 灰度字形。共享 32 × 1 KiB 文件页；A8 字形按实际尺寸分配（单字最大 32×32），按字号和码点哈希查找，LRU 淘汰，最多 256 个字形且位图总计不超过 128 KiB。BK7258 使用 PSRAM，适配层缓存和 FreeType 自定义分配器合计限制 512 KiB。此限制不包括链接库静态数据、系统分配器开销或 LVGL 绘图缓冲。读盘时不等待其他存储操作释放锁，忙时新字形可能暂时缺失；不支持彩色 emoji、复杂文字整形或热切换。

## ACF：预转换点阵方案

在电脑上安装 Python 的 `Pillow` 和 `fonttools`。要让 `test_font` 和应用实际使用 ACF，先移走两个模拟盘的 `ui.ttf`，否则测试会优先使用 TTF。从仓库根目录执行：

```sh
python3 tools/fonts/pack_font.py "$regular" \
    .int_disk/system/fonts/ui.acf
sim/build/test_font   # 用真实字库检查“猫”字的五个字号
sim/build/lvglsim
```

真机同样复制到 `/system/fonts/ui.acf`。如需在实际 UI 强制使用 ACF，先移走两个盘的 `ui.ttf`。

选择 ACF 时读取 `ACFONT01` 文件头和 8192 字节字符位图，校验记录总长度。每个字符按 12/14/16/18/20px 顺序存放五个 4bpp 方格，共 660 字节。仅在内置 MiSans 缺字时按需读取，缓存最近装入的 32 个字形；LVGL 图标保留原有 Montserrat 回退。未安装、文件头或长度错误时继续使用内置字库。存储忙时未缓存字形可能暂时缺失。开机检测和 LCD-only 不访问外置字库。

ACF 支持原始字体覆盖的 Unicode BMP 字符（不含私用区、代理区等）。可用 `--chars '猫狗'` 仅打包指定字符。

## FatFs 快速定位（仅 BK7258）

正常运行时仅对只读字体文件建立簇链映射表（CLMT）。ACF 和 TTF 复用 256 个 DWORD（1 KiB，最多 127 个连续区段）。过度碎片化时自动改用普通定位；其他建表错误会尝试重新打开文件以清除 FatFs 的粘滞错误。其他文件不挂接映射表。注意 `FF_USE_FASTSEEK` 改变 `FIL` 结构布局，FatFs 和所有使用方须用统一配置重新编译。

## 字体 benchmark

板载盘准备**同一份 MiSans Regular** 的 `ui.ttf` 和 `ui.acf`，两个文件都需要。可选在 TF 卡放同一份 `ui.ttf`，最后的 `tf-ttf` 组会单独测试 TF（真机启用 Fast Seek）；没有可用 TF 字体则跳过此组。模拟器在仓库根目录执行 `sim/build/lvglsim --font-bench`，无需 SDL 窗口。真机在本地硬件检测页、板载盘就绪且 USB 未共享时按 **F1**，查看串口 `FontBench`。测试同步执行，结束后再按快门进入主页。缺少后端或字形时会报告 `unavailable` 或样本数不足，模拟器返回非零，其他后端继续测量。

每个后端直接取 16px 字形（绕过内置优先级），计时包含 LVGL 描述符查询、读盘、光栅化或点阵展开、写入 A8 绘图缓冲，不含 LCD 刷屏、颜色混合或页面布局。`init` 为打开和初始化，`cold` 为首次取 32 个不同汉字，`warm` 将这 32 字重复 32 轮，`mixed` 接着取 100 个不同汉字（含先前的 32 字），`repeat` 按同样顺序再取这 100 个字。各阶段不清空操作系统页缓存。`us` 是整段微秒数，`reads/bytes` 为该阶段 BSP 逻辑读请求次数和成功字节数，非物理扇区数；`misses` 为外置字形缓存未命中次数；`peak_alloc` 为 FreeType 适配器累计动态内存峰值（字节），内置和 ACF 为静态分配，显示 0 不代表不占内存。

真机 F1 会分别跑 `acf`/`acf-fast` 和 `freetype`/`freetype-fast`，每轮重新打开字库，前者普通定位，后者尝试建立 CLMT。`clmt_words` 非零才代表建表成功，`map_us` 包含在 `init` 中；`seek_us`、`read_us` 分别是阶段内 `f_lseek`、`f_read` 累计耗时（`f_lseek` 也可能读盘）。两轮使用相同大小的字形缓存，不应把 `-fast` 看作更换缓存策略。模拟器没有 FatFs，只跑普通定位。

建议用 Release 构建、多次运行取中位数。桌面和 BK7258 的 FreeType 版本、编译选项、存储带宽均可能不同，不能用桌面数据推算真机帧率。
