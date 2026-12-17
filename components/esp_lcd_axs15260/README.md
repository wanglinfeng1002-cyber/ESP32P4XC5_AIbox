# ESP LCD AXS15260

AXS15260 MIPI-DSI LCD 与触摸驱动，当前工程使用 ESP-IDF 6.1。

- 452×1280、RGB888、2 Lane MIPI-DSI，每通道 1000 Mbps。总时序 642×1590，61 MHz 对应约 59.76 Hz。
- 板级适配优先用 CST826，地址 0x15，400 kHz。旧款内置触摸为 0x3B、100 kHz，解析 8 字节报文中的首个触点。
- AIbox 接线：SDA=GPIO28、SCL=GPIO29、INT=GPIO27；LCD/TP 共享 GPIO26 复位，背光 GPIO30。

## 初始化顺序

板级适配见 `main/display/panels/axs15260_6_2in_lcd.c`：

1. 配置背光并执行共享硬件复位。
2. 创建 DSI 总线与 DBI IO。默认 240 MHz 时钟源无法整数分频到 61 MHz，板级在创建 DPI 前启用并设置 APLL。ESP-IDF 6.1 使用私有接口 `esp_clk_tree_enable_src()` 持有临时引用，DPI 接管后释放，升级时需核对引用计数。调用 `esp_lcd_new_panel_axs15260()`。驱动在创建 DPI 面板前发送初始化命令。
3. 调用 `esp_lcd_panel_init()` 启动 DPI，再开启显示。用帧完成回调测量约 220 ms 的扫描频率，注销临时回调后开启 GPIO30 背光，并回读 10 kHz PWM 和亮度 85% 对应的 740/1024。
4. 使用 `esp_lcd_axs15260_get_dpi_panel()` 返回的 DPI 句柄接入公共显示层；控制命令仍使用 AXS15260 面板句柄。

默认初始化包含 31 条命令，使用原始参数和延时。默认及自定义命令均检查发送结果，失败时上报具体命令并终止创建；已分配的面板对象会回收。

## 触摸接入

在 LVGL 模式探测 0x15，CST826 以 452×1280 原生坐标上报，旋转交给 LVGL。共享 GPIO26 不重复复位。仅在地址无应答时释放总线，改用下述内置驱动。视频播放独占屏幕时不启动 LVGL 触摸。

### 旧款内置触摸

`axs15260_touch_new()` 创建 I²C 总线和设备并读取固件版本，失败时释放资源。AIbox 传入 `rst_gpio=GPIO_NUM_NC`，避免触摸初始化再次复位已点亮的 LCD。

仅在 INT 事件到来后调用 `axs15260_touch_read()`，不要在 LVGL 定时器内无条件读取 I²C。当前适配使用独立触摸任务和 LVGL EVENT 模式，LVGL 回调只读取缓存。

- 有效报文返回首个触点及 DOWN、CONTACT、UP 事件。
- 按下后的空点报文转为 UP 事件；没有新数据时返回 `ESP_ERR_NOT_FOUND`。
- 连续非法报文达到阈值后执行驱动恢复；共享复位配置下使用 I²C 总线恢复。
- 板级任务读取异常持续 300ms 时补发释放事件，正常静止长按不按空闲时间释放。

公开接口见 `include/esp_lcd_axs15260.h` 和 `include/esp_lcd_touch_axs15260.h`。硬件复位、命令时序及多屏显示旋转由板级适配与公共显示层协调。

## 验证

离线故障注入入口为 `python tools/test-lcd-recovery.py --cc <主机GCC路径>`，覆盖默认初始化各条命令失败后立即返回错误；实际刷新率和触摸时序仍需在对应模组上验证。
