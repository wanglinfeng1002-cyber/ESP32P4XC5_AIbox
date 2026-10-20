# ESP LCD AXS15260

AXS15260 MIPI-DSI LCD 与触摸驱动，当前工程使用 ESP-IDF 6.1。

- 显示：452×1280、2 Lane MIPI-DSI、RGB888；时序由板级适配配置。
- 触摸：I²C 地址 0x3B，默认 100kHz。当前 8 字节报文只解析首个触点，LVGL 使用单点输入。
- AIbox 接线：SDA=GPIO28、SCL=GPIO29、INT=GPIO27；LCD/TP 共享 GPIO26 复位，背光 GPIO30。

## 初始化顺序

板级适配见 `main/display/panels/axs15260_6_2in_lcd.c`：

1. 配置背光并执行共享硬件复位。
2. 创建 DSI 总线与 DBI IO，调用 `esp_lcd_new_panel_axs15260()`。驱动在创建 DPI 面板前发送初始化命令。
3. 调用 `esp_lcd_panel_init()` 启动 DPI，再开启显示。
4. 使用 `esp_lcd_axs15260_get_dpi_panel()` 返回的 DPI 句柄接入公共显示层；控制命令仍使用 AXS15260 面板句柄。

默认初始化包含 31 条命令，使用原始参数和延时。默认及自定义命令均检查发送结果，失败时上报具体命令并终止创建；已分配的面板对象会回收。

## 触摸接入

`axs15260_touch_new()` 创建 I²C 总线和设备并读取固件版本，失败时释放资源。AIbox 传入 `rst_gpio=GPIO_NUM_NC`，避免触摸初始化再次复位已点亮的 LCD。

仅在 INT 事件到来后调用 `axs15260_touch_read()`，不要在 LVGL 定时器内无条件读取 I²C。当前适配使用独立触摸任务和 LVGL EVENT 模式，LVGL 回调只读取缓存。

- 有效报文返回首个触点及 DOWN、CONTACT、UP 事件。
- 按下后的空点报文转为 UP 事件；没有新数据时返回 `ESP_ERR_NOT_FOUND`。
- 连续非法报文达到阈值后执行驱动恢复；共享复位配置下使用 I²C 总线恢复。
- 板级任务读取异常持续 300ms 时补发释放事件，正常静止长按不按空闲时间释放。

公开接口见 `include/esp_lcd_axs15260.h` 和 `include/esp_lcd_touch_axs15260.h`。硬件复位、命令时序及多屏显示旋转由板级适配与公共显示层协调。

## 验证

离线故障注入入口为 `python tools/test-lcd-recovery.py --cc <主机GCC路径>`，覆盖默认初始化各条命令失败后立即返回错误；实际刷新率和触摸时序仍需在对应模组上验证。
