# 🖥️ ESP LCD GX610 组件

GX610 MIPI-DSI LCD 和 Techwin TW31xx 触摸驱动组件，当前按 ESP-IDF v5.5.4 验证。

## 📌 特性

### 🖥️ LCD 驱动
- 控制器: GX610
- 分辨率: 140x1920
- 接口: 2 Lane MIPI DSI
- DSI 速率: 500Mbps/lane
- DPI 像素时钟: 25.38MHz
- 刷新率: 50Hz
- 色深: RGB565 (16位)
- 默认初始化序列来源: 厂家 `9159_140x1920_MIPI_V0.8_5.c`，当前实现固化在 `src/esp_lcd_gx610.c`

### 触摸屏驱动
- 控制器: Techwin TW31xx（协议依据 `tw31xx_FreeRtos_v5.1`）
- 7 位 I2C 地址: 厂家范例地址 0x0C/0x14
- 传输协议: 16 位寄存器地址，事件头与载荷均校验 CRC16，读取后写 DONE 确认
- 最大触摸点: 10 点（当前 LVGL 接入使用首个有效触点）
- I2C 频率: 100kHz (可配置)
- 默认坐标范围: 140x1920
- 当前板卡通过板级连接让 TW3118 TP_RST 与 LCD_RST 共用 GPIO26；共享复位释放 10ms 后立即创建触摸设备，再继续 LCD 命令初始化
- 当前 AIbox 实测扫描到 0x0C 和 0x34，其中 0x0C 为触摸控制器，0x34 为 AXP2101
- 驱动以 0x0C/0x14 地址 ACK 作为设备存在依据；0x10FC 芯片标识读取仅作诊断，不阻断厂家初始化流程，实际事件协议由后续事件头 CRC 验证
- 启动时直接执行已验证独立扫描程序的 `1..126` 全地址循环，地址探测与寄存器读写暂使用 ESP-IDF 旧版 `driver/i2c.h` 事务；当前适配 ESP-IDF v5.5.4，升级 IDF 时需复核旧版 I2C API 兼容性
- 驱动先确认 0x0C/0x14 地址，再按厂家 `tpIntPullEnable=0` 把 GPIO27 配成无内部上下拉、低有效下降沿中断；DONE 后的上升沿不作为新事件
- 厂家说明 INT 可能是 2–20us 低脉冲；驱动内部 ISR 锁存中断并唤醒独立实时任务，任务按厂家 `_tpProbeHandler` 的约 2ms 周期及时完成 I2C 事件读取与 DONE 确认
- 初始化阶段读取一次有效事件头并写 DONE 重新武装事件通道；当前 TW3118 固件不会在该阶段重新发送 PON，且会拒绝 `0x0010` 的 240 字节整块读取，因此厂家固件维护分支的 PON 等待与 `techwin_get_info()` 不作为触摸挂载前置条件
- 按厂家 `_tpNeedToGetSample()` 只在 INT 锁存后读取事件；同时移植 `_tpChkIntActive()` 的 INTN 低电平检查作为漏中断兜底，捕获事件后等待 2ms，避免在控制器尚未完成事件头更新时取得拼接数据
- 空闲轮询会在首次有效 Event=0/DONE 后读到非事件窗口，因此没有硬件边沿时禁止访问 `0x0000`
- TW3118 规格书要求 RESET 上电拉低至少 2ms；当前工程由 LCD 初始化流程通过共享 GPIO26 满足该时序，触摸驱动不得再次单独复位该引脚
- CRC16 算法与厂家 `techwin_GetCRC16()` 一致，并兼容 TW3118 固件可能使用的反向 CRC 字节序；首个无效包会输出原始 16 字节与两种 CRC 计算值，后续错误按 1 秒限频
- 当前工程通过共享 GPIO26 完成 LCD/触摸复位，释放 10ms 后立即通过 `touch_prepare` 创建 I2C、触摸设备和实时事件任务，再继续 LCD 命令初始化；LVGL 启动后只挂载输入设备并读取缓存坐标，不再直接访问 TW31xx I2C

### 横屏显示边界
- GX610 组件保持物理竖屏配置：MIPI DSI/DPI 时序、DPI 帧缓冲和触摸原始坐标均按 140x1920 处理。
- 组件触摸接口支持 `swap_xy`、`mirror_x` 和 `mirror_y`；当前 GX610 配置保持输出物理竖屏坐标。
- 当前工程由 `esp_lvgl_port` 开启软件旋转，并通过 `lv_display_set_rotation()` 设置 90 度横屏，逻辑分辨率为 1920x140。
- LVGL v9 输入路径会按显示旋转自动转换触摸点，触摸回调无需重复做横屏映射。

## 📄 文件结构

```text
esp_lcd_gx610/
├── include/
│   ├── esp_lcd_gx610.h
│   └── esp_lcd_touch_gx610.h
├── src/
│   ├── esp_lcd_gx610.c
│   └── esp_lcd_touch_gx610.c
├── CMakeLists.txt
├── idf_component.yml
└── README.md
```

## 🚀 使用方法

```c
#include "esp_lcd_gx610.h"

esp_lcd_dsi_bus_config_t bus_cfg = GX610_PANEL_BUS_DSI_2CH_CONFIG();
esp_lcd_new_dsi_bus(&bus_cfg, &dsi_bus);

esp_lcd_dbi_io_config_t dbi_cfg = GX610_PANEL_IO_DBI_CONFIG();
esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_cfg, &mipi_io);

esp_lcd_dpi_panel_config_t dpi_cfg =
    GX610_140_1920_PANEL_50HZ_DPI_CONFIG(LCD_COLOR_PIXEL_FORMAT_RGB565);

gx610_vendor_config_t vendor_cfg = {
    .mipi_config = {
        .dsi_bus = dsi_bus,
        .dpi_config = &dpi_cfg,
        .lane_num = GX610_MIPI_LANES,
    },
    .flags.use_mipi_interface = 1,
};

esp_lcd_panel_dev_config_t panel_cfg = {
    .vendor_config = &vendor_cfg,
};

esp_lcd_new_panel_gx610(mipi_io, &panel_cfg, &panel);
esp_lcd_panel_init(panel);
```

## 📝 说明

- `GX610_140_1920_PANEL_50HZ_DPI_CONFIG()` 是新的 GX610 推荐配置。
- `GX610_160_1920_PANEL_50HZ_DPI_CONFIG()` 仍保留为兼容别名，但实际也会展开为 GX610 140x1920 @ 50Hz 配置。
- `GX610_452_1280_PANEL_60HZ_DPI_CONFIG()` 仍保留为兼容别名，但实际也会展开为 GX610 140x1920 @ 50Hz 配置。
- 默认 GX610 初始化需要 MIPI Generic Short/Long Write，驱动会在 DPI 面板创建前发送完整初始化序列。
- 厂家 `Generic_Short_Write_1P(addr, val)` 会按 MIPI Generic Short Write 2 字节包发送。
- 初始化命令发送后会等待 DSI 命令 FIFO 空闲，避免连续长短包过快导致面板漏配置。
- 初始化阶段会关闭 DSI 命令 ACK，DPI Video Mode 创建后会关闭 Video Frame ACK，用于兼容不回 ACK 的 GX610 模组并保持连续视频流。
- 如需横屏，推荐沿用 `esp_lvgl_port` 软件旋转，不建议在 GX610 面板组件内改动 MIPI Video Mode 时序。
