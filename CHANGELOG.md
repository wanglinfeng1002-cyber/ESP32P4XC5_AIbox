# 变更记录

## 2026-12-17 — GX076 触摸款与 AXS15260D 适配

- `0aee4b78` 新增 7.6 寸 GX076-30MB-A1 的 GT911 触摸选项 `lcd_panel_ili9881c_7_6in_gt911`，保留同款无触摸选项。两者均为 ILI9881C、800×800、RGB888，默认旋转 180°。1200×1200 的 GX076F 继续使用 HX8279。
- 6.2 寸 AXS15260D 沿用原选屏项。APLL 调至 61 MHz，理论刷新率约 59.76 Hz。GPIO30 背光采用 10 kHz、10 位 PWM，亮度 85%，Gamma 2.0。优先探测 CST826（0x15），无应答时回退至内置触摸（0x3B）。保留原厂 VCOM 初始化值。
- [面板清单](docs/branches/mipi_lcd.md)从 32 项增至 33 项，默认仍为 3.4 寸 HL034BHD8893ANT。ESP-IDF 6.1 下分别编译通过 6.2 寸、7.6 寸触摸和无触摸、11.6 寸及默认 3.4 寸配置。本轮未烧录，新增触摸款和更新后的 6.2 寸参数待实测。

## 2026-12-12 — 海量视界三款屏幕与 4 寸闪烁修正

- `afb68fd0` 新增 2.8 寸 ST7701S 圆屏 HL028BWV8541DCT4，480×480、RGB888、CST836U。用户确认显示正常，已读取变化的触摸坐标。保留原有 2.76 寸 CST826 选项。
- 新增 4 寸 JD9365DA-H3 方屏 HL040BHD8904ACT，720×720、RGB888、FT6336U。初版约 38 Hz 时出现闪烁，改用 40 MHz 像素时钟和 880×760 总时序后实测 59.81 Hz，用户确认闪烁消失。
- 新增 3.4 寸 JD9365DA-H3 无触摸圆屏 HL034BHD8893ANT，800×800、RGB888，设为默认配置。实测 60.88 Hz，用户确认显示正常、无闪烁。原有 BOE 3.4 寸 GT911 配置继续保留。

## 2026-12-05 — `mipi_lcd` / 新增 4.5 寸 GH7002-01 (HL045SG001-M)

- 新增 `lcd_panel_gh7002_4_5in`（海量视界 `HL045SG001-M` / `ZH043IA-02A`，4.5 寸、1024×768、RGB888、双通道 MIPI DSI、无触摸），并设为当前选屏，保留既有面板选项。
- 逐条移植厂家初始化文件（158 条 `Generic_Short_Write_1P` 经 DSI HAL `0x23` 短写下发 + 2 条 `DCS_Short_Write_NP` `0x11`/`0x29`），跳过注释掉的 G2.5 块，**排除底部 `for otp all` OTP 烧录段**；保留 Page 8 `0x20=0x80` 自动 Lane 适配；按厂家时序 `HSA/HBP/HFP=80/80/90`、`VSA/VBP/VFP=8/8/16` 配置 `DPI 60MHz`（约 `58.87Hz`）与 `900Mbps/lane`。
- 涉及文件：`main/display/panels/gh7002_4_5in_lcd.h`、`main/display/panels/gh7002_4_5in_lcd.c`、`main/display/lcd_panel.h`、`main/CMakeLists.txt`、`main/lcd_panel_select.h`、`README.md`、`docs/branches/mipi_lcd.md`、`CHANGELOG.md`。
- 验证：ESP-IDF 6.1 构建通过（`Project build complete.`，`build/p4_mipi_lcd.bin` 大小 `0x135a90` 字节，ELF SHA256 `fecfe12e3…`）；在 `COM322`（ESP32-P4 v3.2，MAC `80:f1:b2:d7:8c:54`）按 `flash_args` 全量烧录，bootloader（`0x2000`）、分区表（`0x8000`）、应用（`0x10000`）三段哈希校验均通过。
- 串口实测日志（10 秒采集）：复位后 ELF SHA256 `fecfe12e3…` 与构建产物一致；`LCD ID` 实机回读为 **`70 02 01`**；158 条 Generic + 2 条 DCS 初始化序列发送完成，`1024x768 RGB888`（2 Lane / 900Mbps、DPI 60MHz≈58.87Hz）就绪；SD 卡超时后回退启动 `lv_demo_widgets`，采集期间无崩溃、重启或 DPI 超时。实际屏幕点亮画面待现场目视验收。

## 2026-12-05 — `mipi_lcd` / 新增 3.49 寸 JD9365DA-H3 最小初始化

- 新增 `lcd_panel_jd9365da_3_49in`（海量视界 `HL035BVG8899ANT`，3.49 寸、640×480、RGB565、双通道 MIPI DSI、无触摸），不使用厂家扩展初始化代码（仅发送 `0x11` SLPOUT 与 `0x29` DSPON，保留模组出厂 OTP），并设为当前选屏；保留 9.3 寸及其他既有面板选项。
- 涉及文件：`main/display/panels/jd9365da_3_49in_lcd.h`、`main/display/panels/jd9365da_3_49in_lcd.c`、`main/display/lcd_panel.h`、`main/CMakeLists.txt`、`main/lcd_panel_select.h`、`README.md`、`docs/branches/mipi_lcd.md`、`CHANGELOG.md`。
- 验证：ESP-IDF 6.1 构建通过（`Project build complete.`，`build/p4_mipi_lcd.bin` 大小 `0x137110` 字节）；在 `COM322`（ESP32-P4 v3.2，MAC `80:f1:b2:d7:8c:54`）按 `flash_args` 全量烧录，bootloader（`0x2000`）、分区表（`0x8000`）、应用（`0x10000`）三段哈希校验均通过。
- 串口实测日志（10 秒采集）：复位后 ELF SHA256 `cd5668201…` 与构建产物一致；`LCD ID` 回读 `93 65 04`；面板最小初始化完成（`640x480, RGB565, DPI 24MHz≈59.9Hz`），SD 卡超时后回退启动 `lv_demo_widgets`，采集期间无崩溃、重启或 DPI 超时。屏幕实际显示画面待现场目视验收（本驱动未使用厂家扩展初始化表，是否依赖出厂 OTP 需以实屏亮屏结果为准）。

## 2026-12-05 — `mipi_lcd` / 切换为 9.3 寸 JD9365TN

- 启用 `lcd_panel_jd9365tn_9_3in`（600×1600、RGB565、双通道 MIPI DSI、In-Cell 触摸 `0x68`），保留 6.9 寸驱动及选项，同步更新当前面板和视频文件名说明。
- 涉及文件：`main/lcd_panel_select.h`、`README.md`、`docs/branches/mipi_lcd.md`、`CHANGELOG.md`。
- 验证：ESP-IDF 6.1 构建通过；在 `COM322`（ESP32-P4 v3.2，MAC `80:f1:b2:d7:8c:54`）全量烧录，bootloader、分区表和应用三段哈希校验通过。复位后串口 ELF 指纹 `39d376d22…` 与构建一致；面板初始化、LVGL widgets 启动及触摸识别（ID `0x9069`）和挂载已确认，采集期间未见崩溃或 DPI 超时。
- SD 卡初始化超时并回退至 LVGL，日志另有 GPIO42 冲突及 GPIO 中断服务重复安装提示；实际画面与触摸落点待现场验收。

## 2026-12-03 — `mipi_lcd` / 华迪创显全宽彩条诊断

- 启用 600 列 DSI 主机硬件竖彩条以绕过 LVGL 绘制与裁切，关闭视频启动后的 DSI 回读，去除旧表的 `0xC6` 写入；保持已验证的 FL7707 系列解锁、双通道与扫描尺寸设置，不引入其他模组的电源或 GIP 参数。
- 涉及文件：`main/display/panels/hd69005_6_9in_lcd.c`、`CHANGELOG.md`。
- 验证：ESP-IDF 6.1 构建通过；已在 `COM305`（ESP32-P4 v3.2）烧录，三段镜像哈希校验均通过。复位后串口报告 ELF 指纹 `44dd08bf2...`，与本次构建一致；DSI 主机已开启 600 列硬件竖彩条。8 秒采集中 LVGL 已启动，但反复等待 DPI 帧完成超时；硬件彩条绕过 LVGL。现场确认：仍然只有背光，未见彩条，显示验收未通过；不能据主机日志判断面板已收到高速视频。
- 手册复核：当前卖家表的 `C1` 第 3、4 参数 `32 32` 落在 FL7707N 手册第 150–151 页规定的 `VRP/VRN` 停止编码区间，与此前本屏不写该表时回读的 `16 16` 不同。尚未验证仅恢复这两个字段的效果，本轮未更改或烧录固件。

## 2026-12-03 — `mipi_lcd` / 华迪创显退睡寄存器诊断

- 诊断版停用旧面板初始化表，只在退睡后读取寄存器并按原值调整双通道位，不写入 OTP，不覆盖电源、GIP 或 Gamma。
- 涉及文件：`main/display/panels/hd69005_6_9in_lcd.c`、`CHANGELOG.md`。
- 验证：ESP-IDF 6.1 构建及 `COM305` 三段烧录哈希校验通过。退睡后回读 `B2=C8 02 A0`、`B8=24 22 20 03`、`BA=11 41 06 FB`、`C1=53 C0 16 16`、`E9=04 00 44 00`、`EA=94 00 00 00`；通道位原本即为双通道，未观察到模组所需的扫描尺寸配置。LVGL 已启动，实际画面待确认。

## 2026-12-03 — `mipi_lcd` / 修正华迪创显面板双通道初始化

- 实机回读确认 `F1 12 87` 可解锁，替换无效的 `F1 12 83`，移除旧 ST7703 表的 `0xB1`，将 `0xB2` 改为 600×1424 扫描编码，保留退睡后补写双通道；修复多字节诊断输出截断。
- 涉及文件：`main/display/panels/hd69005_6_9in_lcd.c`、`README.md`、`CHANGELOG.md`。
- 验证：ESP-IDF 6.1 构建通过；`COM305` 全量烧录三段哈希均通过。实机回读 ID `38 21 1F`、退睡后 `0xBA=31 81 05 F9`、`0xB2=64 05 78`、`0xB6=4E 4E`、`0xCC=0B`、`0x0A=9C`，DSI 主机诊断寄存器为零。主机发送 RGB565，面板 `0x0C` 仍为 `0x70`；实际画面待现场确认，触摸排线未接。

## 2026-12-03 — `mipi_lcd` / 华迪创显双通道显示诊断

- 现场反馈画面有花纹，触摸排线未接。保留双通道 `0x31` 及退睡后补写流程，临时启用初始化前后的面板寄存器回读，区分通道配置、像素格式和时序问题。
- 涉及文件：`main/display/panels/hd69005_6_9in_lcd.c`、`CHANGELOG.md`。
- 验证：ESP-IDF 6.1 构建通过，静态核对 `0xBA` 参数长度与退睡前后写入顺序通过；诊断版尚未烧录或实机验证。

## 2026-12-03 — `mipi_lcd` / 华迪创显 HD69005C30-V1

- 新增 6.9 寸 280×1424 双通道 MIPI-DSI 面板及 GT9110 电容触摸，设为当前选屏，保留海量视界同尺寸无触摸款。
- 涉及文件：`main/display/panels/hd69005_6_9in_lcd.c`、`main/display/panels/hd69005_6_9in_lcd.h`、`main/display/lcd_panel.h`、`main/lcd_panel_select.h`、`main/CMakeLists.txt`、`README.md`、`docs/branches/mipi_lcd.md`、`CHANGELOG.md`。
- 验证：ESP-IDF 6.1 固件构建通过，新驱动无编译警告；厂家 24 条命令及 2 条退睡补写命令逐字节校验通过。已在 `COM305`（ESP32-P4 v3.2，MAC `80:f1:b2:d7:b6:28`）全量烧录，`0x2000`、`0x8000`、`0x10000` 三段写入哈希均通过。
- 串口确认 ST7703 驱动及 HD69005 面板初始化成功；SD 卡初始化超时，已回退至 280×1424 LVGL widgets。GT9110 在 SDA=28、SCL=29、INT=27 的接线配置下探测 `0x5D` / `0x14` 无应答（`ESP_ERR_NOT_FOUND`），未通过触摸验证；实际点亮与裁切效果待现场确认。

## 2026-12-01 — `mipi_lcd` / GX610 触摸高度镜像

- 默认横屏 1920×140 下翻转触摸上下方向，保留左右触摸方向和画面方向。
- 涉及文件：`main/display/panels/gx610_12in_lcd.c`、`README.md`、`CHANGELOG.md`。
- 验证：ESP-IDF 6.1 构建通过；横屏四角和历史触点坐标计算通过。已烧录 `COM305`，三段写入哈希校验通过；串口确认 TW3118 初始化、触摸挂载与 LVGL 启动，实际触摸落点待验证。

## 2026-12-01 — `mipi_lcd` / GX610 触摸版

- 无触摸版本实物显示异常，按要求切换为 GX610 内置触摸版；显示时序未修改。
- 涉及文件：`main/lcd_panel_select.h`、`README.md`、`CHANGELOG.md`。
- 验证：ESP-IDF 6.1 构建通过；`COM358` 三段烧录哈希均通过。补采日志确认触摸首次探测超时，重试时地址 `0x0C` 应答，挂载到 LVGL 后读到原生坐标范围 1920×140。日志有触摸通信告警；画面和实际触摸操作待现场确认。

## 2026-12-01 — `mipi_lcd` / GX610

- 切换为 GX610 12 寸长条屏无触摸配置，物理分辨率 140×1920，默认横屏逻辑分辨率 1920×140。
- 涉及文件：`main/lcd_panel_select.h`、`README.md`、`CHANGELOG.md`。
- 验证：ESP-IDF 6.1 构建通过；通过 `COM358` 烧录，三段写入均通过哈希校验；串口确认 GX610 驱动初始化与 LVGL widgets 启动。SD 卡未挂载，已回退 LVGL；屏幕实际画面待确认，未验证触摸。
