# AtomCam 界面字体

模拟器与 BK7258 共用 `app/fonts/` 下的 LVGL 4bpp 点阵字库。普通构建不需要原始字体或 Node.js。`app/app_font.h` 定义字号角色；创建页面用 `app_screen_create()` 继承 16px 正文字体。12/14px 使用 MiSans Medium，16px 使用 Regular，18/20px 使用 Demibold。各字号回退到同尺寸 Montserrat 以显示 LVGL 图标，主页大图标单独用 24px Montserrat。

修改中文界面字符串后，在仓库根目录运行（需要 Python 3、Node.js 和 npm，首次使用 npx 需下载 lv_font_conv 1.5.3）：

```sh
python3 tools/fonts/generate_fonts.py --font-dir ~/Downloads/MiSans
cmake --build sim/build -j
ctest --test-dir sim/build --output-on-failure
./embed/build_bk7258.sh
```

生成器扫描 `app/` 和 `embed/ap/` 顶层 `.c`、`.h` 的 UTF-8 字符串字面量，并包含可打印 ASCII。用 `--extra '你好世界'` 预留动态文字，每次重新生成都需传入。也可以用 `--font /path/to/font.ttf` 代替 `--font-dir`，以同一份转换器支持的 TTF/OTF 生成所有字号。缺字时生成失败，不替换现有字库。更新时一并提交五个生成文件，发布前核对所用字体的授权条件。

内置字体不依赖存储挂载。模拟器冒烟测试检查主页、设置中文字形和图标回退；更换字体后还需检查行高、长文本及真机显示。

## 可选：外置补充字库

在电脑上安装 Python 的 `Pillow` 和 `fonttools`，从仓库根目录执行：

```sh
python3 tools/fonts/pack_font.py ~/Downloads/MiSans/MiSans/ttf/MiSans-Regular.ttf \
    .int_disk/system/fonts/ui.acf
sim/build/test_font   # 用真实字库检查“猫”字的五个字号
sim/build/lvglsim
```

模拟器按工作目录查找 `.int_disk`。真机在硬件检测页进入 USB 存储模式，将 `ui.acf` 复制到**板载盘**的 `/system/fonts/ui.acf`（目录如不存在请创建），安全弹出并退出共享后按快门进入主页。字库不包含在 OTA 包中。更换外置文件不用重新编译，需重新进入应用。不要在运行中改写字库。

完整应用启动时读取 `ACFONT01` 文件头和 8192 字节字符位图，校验记录总长度。每个字符按 12/14/16/18/20px 顺序存放五个 4bpp 方格，共 660 字节。仅在内置 MiSans 缺字时按需读取，缓存最近装入的 32 个字形；LVGL 图标保留原有 Montserrat 回退。未安装、文件头或长度错误时继续使用内置字库。存储忙时未缓存字形可能暂时缺失。开机检测和 LCD-only 不访问外置字库。

支持原始字体覆盖的 Unicode BMP 字符（不含私用区、代理区等），不是直接加载 TTF，不支持彩色 emoji、复杂文字整形或整套 UI 字体热切换。可用 `--chars '猫狗'` 仅打包指定字符。打包其他字体前请确认授权。
