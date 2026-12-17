# mipi_lcd｜MIPI-DSI 多屏适配与验收

本分支用于 ESP32-P4X 多屏点亮、触摸联调、LVGL widgets 和 SD 卡 MJPEG 视频播放。启动时按 `main/lcd_panel_select.h` 的 `LCD_PANEL_ACTIVE` 选择一块面板。显示通用层负责缓冲提交、刷新同步和旋转，面板驱动提供初始化序列、时序、分辨率及触摸回调。

## 当前支持数量

| 检查对象 | 可选屏幕配置 | 选中面板 |
| --- | ---: | --- |
| 本分支当前版本 | **33** | JD9365DA-H3，海量视界 HL034BHD8893ANT，3.4 寸圆屏，800×800，RGB888，无触摸 |
| 历史基线 `afb68fd0` | **32** | HL034BHD8893ANT，3.4 寸圆屏，800×800，RGB888，无触摸 |
| 历史基线 `60162667` | **29** | GH7002-01，海量视界 HL045SG001-M (ZH043IA-02A)，4.5 寸，1024×768，RGB888，无触摸 |
| 历史基线 `00d1b54b` | **25** | JD9365TX GXTI116-I4024E30A-01，11.6 寸长条屏，408×1920 |
| 历史基线 `e49ec44d` | **24** | HX8279-D01 GX076F-30MB-A1，7.6 寸，1200×1200 |
| 历史基线 `56d4b6a0` | **24** | ILI9881C GX076-30MB-A1，7.6 寸，800×800 |

数量按同时具备选屏项、描述符声明、定义及 CMake 源文件登记的配置计算。本分支的 33 项包含 **20 项带触摸、13 项无触摸、19 种有效分辨率**。GX610 和 GX076 各有带触摸和无触摸两个配置，合并后按面板系列统计为 **31 项**。历史版本 `e49ec44d` 相比 `56d4b6a0` 已包含 HX8279 的 GOA 点亮时序、双芯 DSI 冲突和 GT911 轮询修正。

## 33 项配置清单

下表分辨率为有效显示区，表中的宏可直接作为 `LCD_PANEL_ACTIVE` 的值。驱动细节按对应提交查看。

| 尺寸与型号 | 有效分辨率 | 默认色彩 | 触摸 | 选屏描述符 |
| --- | --- | --- | --- | --- |
| 2.1 寸 ST7701 圆屏 | 480×480 | RGB565 | 无 | `lcd_panel_st7701_2_1in` |
| 2.76 寸 ST7701 圆屏 | 480×480 | RGB565 | CST826 | `lcd_panel_st7701_2_76in` |
| 2.8 寸 ST7701S 圆屏，海量视界 HL028BWV8541DCT4 | 480×480 | RGB888 | CST836U，0x15 已读到坐标 | `lcd_panel_st7701s_2_8in` |
| 3.4 寸 JD9365DA-H3，BOE QV034LDQ-N80 | 800×800 | RGB565 | GT911 | `lcd_panel_jd9365da_3_4in` |
| 3.4 寸 JD9365DA-H3 圆屏，海量视界 HL034BHD8893ANT | 800×800 | RGB888 | 无 | `lcd_panel_hl034bhd8893ant` |
| 3.49 寸 JD9365DA-H3，海量视界 HL035BVG8899ANT | 640×480 | RGB565 | 无 | `lcd_panel_jd9365da_3_49in` |
| 4 寸 JD9365DA-H3 方屏，海量视界 HL040BHD8904ACT | 720×720 | RGB888 | FT6336U，实测 0x48，后备 0x38 | `lcd_panel_hl040bhd8904act` |
| 4 寸 ST7703 方屏 | 720×720 | RGB565 | GT911 | `lcd_panel_st7703_4in` |
| 4 寸 ST7703 圆屏，8685 | 720×720 | RGB565 | 无 | `lcd_panel_st7703_4in_round` |
| 4 寸 FL7703 | 720×720 | RGB565 | FT6336U，地址 `0x48` | `lcd_panel_fl7703_4in` |
| 4 寸 JD9365DA-H3，BOE QV040LDQ-N80 | 720×720 | RGB565 | GT911 | `lcd_panel_jd9365da_4in` |
| 4.5 寸 GH7002-01，海量视界 HL045SG001-M (ZH043IA-02A) | 1024×768 | RGB888 | 无 | `lcd_panel_gh7002_4_5in` |
| 4.58 寸 ST7701S，HL046AQV8844ANT | 320×960 | RGB565 | 无 | `lcd_panel_st7701s_4_58in` |
| 5 寸 JD9365，8862A | 720×1280 | RGB565 | 无 | `lcd_panel_jd9365_5in` |
| 5.08 寸 JD9365TX，IVO G050PH | 720×720 | RGB565 | Jadard In-Cell | `lcd_panel_jd9365tx_5_08in` |
| 6.2 寸 AXS15260D | 452×1280 | RGB888 | 优先 CST826 0x15，兼容内置触摸 0x3B | `lcd_panel_axs15260_6_2in` |
| 6.36 寸 GC9503，JBS636VAN01-P2 | 360×960 | RGB565 | 无 | `lcd_panel_gc9503_6_36in` |
| 6.9 寸 FL7707-G5，HL070BFW8639ANT | 280×1424 | RGB565 | 无 | `lcd_panel_fl7707_6_9in` |
| 6.9 寸 FL7707/ST7703，华迪创显 HD69005C30-V1 | 280×1424 | RGB565 | GT9110，优先 `0x5D` | `lcd_panel_hd69005_6_9in` |
| 7 寸 FL5893DC，GX070R-40MT-A1 圆屏 | 1080×1080 | RGB888 | GT9271，`0x5D` | `lcd_panel_fl5893_7in` |
| 7.6 寸 HX8279-D01，GX076F-30MB-A1 | 1200×1200 | RGB888 | GT911 | `lcd_panel_hx8279_7_6in` |
| 7.6 寸 ILI9881C，GX076-30MB-A1 | 800×800 | RGB888 | 无 | `lcd_panel_ili9881c_7_6in` |
| 7.6 寸 ILI9881C，GX076-30MB-A1 触摸款 | 800×800 | RGB888 | GT911 | `lcd_panel_ili9881c_7_6in_gt911` |
| 9.2 寸 FL7707N，AV092K5U-N10 | 462×1920 | RGB565 | 无 | `lcd_panel_fl7707n_9_2in` |
| 9.3 寸 JD9365TN，TM093XYKS01-00 / GX093-I4018E30A-05 | 600×1600 | RGB565 | In-Cell，地址 `0x68` | `lcd_panel_jd9365tn_9_3in` |
| 10.1 寸 JD9365 | 800×1280 | RGB565 | 无 | `lcd_panel_jd9365_10_1in` |
| 10.1 寸 JD9366 | 800×1280 | RGB565 | JD9366T | `lcd_panel_jd9366_10_1in` |
| 10.2 寸 FL51277，GX1011S20217 | 440×1920 | RGB888 | TDDI Sitronix，地址 `0x55` | `lcd_panel_fl51277_10_2in` |
| 10.25 寸 JD9366TC，INX A325 | 720×1920 | RGB888 | In-Cell，地址 `0x68` | `lcd_panel_jd9366tc_10_25in` |
| 11.6 寸 JD9365TX，GXTI116-I4024E30A-01 | 408×1920 | RGB888 | In-Cell，地址 `0x68` | `lcd_panel_jd9365tx_11_6in` |
| 12 寸 GX610 带触摸款 | 140×1920 | RGB565 | GX610 内置触摸 | `lcd_panel_gx610_12in` |
| 12 寸 GX610 无触摸款 | 140×1920 | RGB565 | 无 | `lcd_panel_gx610_12in_notouch` |
| 12.3 寸 JD9366TC，GX123-40MB-A1 | 720×1920 | RGB888 | In-Cell，地址 `0x68` | `lcd_panel_jd9366tc_12_3in` |

11.6 寸 JD9365TX 与 5.08 寸共用 `jd9365tx_5_08in_lcd.c` 内的触摸及部分显示初始化流程。10.25 和 12.3 寸共用 `jd9366tc_10_25in_lcd.c`，分别提供描述符。部分条形屏的 DPI 扫描宽度大于可见区，视频文件按上表有效分辨率准备。

## 切换屏幕与视频测试

HL034BHD8893ANT 的供电表与引脚表存在差异，接线前按 [README](../../README.md) 核对 IOVCC、复位电平及背光驱动。

1. 核对模组料号、排线信号、背光供电和触摸连接，在 `main/lcd_panel_select.h` 启用对应项。
2. 使用 ESP-IDF 6.1 构建。该分支默认目标为 ESP32-P4 v3.x、16 MB Flash。新构建应按生成的 `flash_args` 核对写入地址。
3. SD 卡 `videos/` 下优先匹配 `ysjf_<宽>x<高>_30fps.avi`，其次匹配 `anime_`、`testsrc2_` 和其他适配的 AVI。支持单路 MJPEG、无音轨。没有合适素材或播放失败时进入 LVGL widgets，BOOT 键可旋转界面。
4. 素材生成工具 `tools/panel-videos.psd1` 当前预设 **15 种**尺寸。仓库里新增的 408×1920 和 1080×1080 配置需另行准备对应尺寸的视频。

## 已有验收证据

- **3.4 寸无触摸圆屏 HL034BHD8893ANT** 构建 `9297a412` 在 ESP32-P4 v3.2 上三段写入及回读校验通过。双通道 RGB888，APLL 45 MHz，DPI 实测 60.88 Hz。SD 卡挂载超时后进入 800×800 LVGL 演示页，串口观察 36 秒未见异常重启，用户确认显示正常、无闪烁。

- **4 寸 HL040BHD8904ACT** 构建 `752e23d8` 在 ESP32-P4 v3.2 上测得 DPI 59.81 Hz，用户确认闪烁消失。首次启动和 5 次 USB 复位均进入 LVGL，已读取触摸坐标。初版 `4b5bbad4` 曾在面板初始化前发生两次主任务创建异常，后续未复现，根因待查。

- **11.6 寸 JD9365TX**：提交 `00d1b54b` 的 README 记录用户确认显示和触摸正常，有串口坐标与抬手报点。双 Lane、60 MHz DPI、720 Mbps/Lane，非突发同步脉冲。
- **7 寸 FL5893**：双 Lane、720 Mbps/Lane、DPI 60 MHz，1080×1080 RGB888，非突发同步脉冲，标称约 39.3 Hz。面板页 8 `0x20` 覆盖为 `0x33`，`0x2B` 保留复位值；启动视频前用 LP 抽检关键页。上一版 48 MHz 突发模式已显示 LVGL，但画面黑白且偏模糊；用户确认当前配置可正常使用。GT9271 已读出原生 1080×1080，GPIO26 共用复位、GPIO27 INT、GPIO28/29 SDA/SCL；已启用触摸 X/Y 双轴镜像，LVGL 落点待实测确认。
- **7.6 寸 HX8279 GX076F**：CNB 修复版本有用户显示确认与 GT911 接入记录。800×800 的 ILI9881C GX076 是独立配置，FPC 选型时按完整模组后缀核对。
- **4 寸 ST7703 8685 圆屏**：本机已有 720×720 的完整 BIN 构建和镜像校验记录，面板目视结果未记录。编译时选用带 `_round` 的描述符。
- **6.36 寸 GC9503、6.9 寸 FL7707、5 寸 JD9365**：历史提交分别记录 `9fa99d13`、`b4e0ee45`、`1d0f6743` 的点亮结果。历史实测绑定当时的硬件及提交。

计数依据为 [选屏头文件](../../main/lcd_panel_select.h)、[面板声明](../../main/display/lcd_panel.h) 与 [构建登记](../../main/CMakeLists.txt)；分支内既有 [HX8279 说明](../hx8279_7_6in.md) 和 [ILI9881C 说明](../ili9881c_7_6in.md)。
