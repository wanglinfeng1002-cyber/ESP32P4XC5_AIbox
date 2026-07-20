# ESP LCD Touch JD9366

JD9366T 触摸控制器的 `esp_lcd_touch` 适配层，使用 I2C 地址 `0x68` 和 32 位 BackDoor 寄存器地址。

协议与坐标解析移植自 `E:\ESP32P4\ESP32P4-10.1IN-JD9366` 仓库 `main` 分支。当前 AIbox 板的 LCD 与触摸共用复位脚，板级代码传入 `GPIO_NUM_NC`，避免在屏幕点亮后再次复位 LCD。

AIbox 使用 GPIO27 作为低有效触摸中断。`esp_lvgl_port` 在提供 INT 引脚时会使用事件模式，因此驱动必须把 GPIO27 配为下降沿触发；若保持 `GPIO_INTR_DISABLE`，触摸虽然初始化成功，但 LVGL 不会读取坐标。启动后应看到“触摸中断 GPIO27 已配置为下降沿触发”，前 10 个有效触摸帧会输出原始数据和换算坐标。
