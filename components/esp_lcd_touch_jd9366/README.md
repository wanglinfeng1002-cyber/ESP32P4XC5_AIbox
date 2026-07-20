# ESP LCD Touch JD9366

JD9366T 触摸控制器的 `esp_lcd_touch` 适配层，使用 I2C 地址 `0x68` 和 32 位 BackDoor 寄存器地址。

协议与坐标解析移植自 `E:\ESP32P4\ESP32P4-10.1IN-JD9366` 仓库 `main` 分支。当前 AIbox 板的 LCD 与触摸共用复位脚，板级代码传入 `GPIO_NUM_NC`，避免在屏幕点亮后再次复位 LCD。
