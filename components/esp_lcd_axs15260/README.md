# AXS15260D LCD 与触摸组件

本组件提供 AXS15260D 6.2 寸 MIPI-DSI 面板和 I2C 触摸底层驱动。当前 AIbox 使用 452×1280、2 Lane、RGB888 面板链路，应用层通过 LVGL 软件旋转为 1280×452 横屏。

## LCD 接口

```c
#include "esp_lcd_axs15260.h"

esp_lcd_new_panel_axs15260(io, &panel_cfg, &panel);
esp_lcd_panel_handle_t dpi_panel = esp_lcd_axs15260_get_dpi_panel(panel);
```

面板初始化序列和 DPI 时序由 `include/esp_lcd_axs15260.h` 与 `src/esp_lcd_axs15260.c` 提供。板级复位、背光和 MIPI PHY LDO 不在组件内固定，由应用工程负责。

## 触摸接口

```c
axs15260_touch_config_t cfg = {
    .i2c_bus = shared_i2c_bus,
    .rst_gpio = GPIO_NUM_NC,
    .int_gpio = GPIO_NUM_27,
    .i2c_freq_hz = 100000,
};

axs15260_touch_handle_t touch = NULL;
ESP_ERROR_CHECK(axs15260_touch_new(&cfg, &touch));
```

`i2c_bus` 非空时，驱动复用调用方创建的总线，并且在删除触摸句柄时不销毁共享总线。当前 Sila P4+C5 板上，触摸与 AXP2101 共用 I2C1；触摸复位与 LCD 复位共线，因此必须传 `GPIO_NUM_NC`，不能由触摸驱动单独脉冲复位。

## 稳定触摸约束

- 推荐使用 GPIO INT 唤醒独立触摸任务，LVGL `read_cb` 只读取缓存。
- 全 `FF` 帧表示当前中断没有新数据，返回 `ESP_ERR_NOT_FOUND`，不计入异常。
- 手势字段、ESD 字段、点数、事件类型和物理坐标均严格校验。
- 连续异常达到阈值后，有独立复位脚时执行硬复位；无独立复位脚时执行 `i2c_master_bus_reset()`，随后重新读取固件版本。
- `ESP_ERR_NOT_FOUND` 不等同于松开事件；只有控制器给出抬起或空点帧且此前处于按下状态时，驱动才生成松开状态。

当前实现依赖 ESP-IDF 5.5 的新 I2C master API。移植到其他 IDF 版本时，需要复核 `i2c_master_bus_reset()`、GPIO ISR 服务和 MIPI DSI 结构兼容性。
