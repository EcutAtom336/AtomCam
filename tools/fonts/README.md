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

此方案不依赖存储挂载，也不在运行时解析字体。文件名、SSID 等动态内容只支持字库已包含的字符；新增字形需要重新生成和编译。模拟器冒烟测试检查主页、设置中文字形和图标回退；更换字体后还需检查行高、长文本及真机显示。
