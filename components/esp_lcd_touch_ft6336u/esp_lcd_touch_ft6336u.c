#include <string.h>
#include "esp_log.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c.h"
#include "driver/gpio.h"
#include "esp_lcd_touch_ft6336u.h"

static const char *TAG = "FT6336U";

/* FT6336U寄存器地址定义 - 参考FT6X36驱动 */
#define FT6336U_DEVICE_MODE         0x00
#define FT6336U_GEST_ID             0x01
#define FT6336U_TD_STATUS           0x02
#define FT6336U_TOUCH1_XH           0x03
#define FT6336U_TOUCH1_XL           0x04
#define FT6336U_TOUCH1_YH           0x05
#define FT6336U_TOUCH1_YL           0x06
#define FT6336U_TOUCH1_WEIGHT       0x07
#define FT6336U_TOUCH1_MISC         0x08
#define FT6336U_TOUCH2_XH           0x09
#define FT6336U_TOUCH2_XL           0x0A
#define FT6336U_TOUCH2_YH           0x0B
#define FT6336U_TOUCH2_YL           0x0C
#define FT6336U_TOUCH2_WEIGHT       0x0D
#define FT6336U_TOUCH2_MISC         0x0E
#define FT6336U_ID_G_THGROUP        0x80
#define FT6336U_ID_G_THPEAK         0x81
#define FT6336U_ID_G_THCAL          0x82
#define FT6336U_ID_G_THWATER        0x83
#define FT6336U_ID_G_THTEMP         0x84
#define FT6336U_ID_G_CTRL           0x86
#define FT6336U_ID_G_TIME_ENTER_MONITOR  0x87
#define FT6336U_ID_G_PERIODACTIVE   0x88
#define FT6336U_ID_G_PERIODMONITOR  0x89
#define FT6336U_ID_G_AUTO_CLB_MODE  0xA0
#define FT6336U_ID_G_LIB_VERSION_H  0xA1
#define FT6336U_ID_G_LIB_VERSION_L  0xA2
#define FT6336U_ID_G_CIPHER         0xA3
#define FT6336U_ID_G_MODE           0xA4
#define FT6336U_ID_G_PMODE          0xA5
#define FT6336U_ID_G_FIRMID         0xA6
#define FT6336U_ID_G_STATE          0xA7
#define FT6336U_CHIPID              0xA3  // 修正芯片ID寄存器地址
#define FT6336U_PANEL_ID            0xA8  // 面板ID寄存器

#define FT6336U_TOUCH_POINTS_MAX    2
#define FT6336U_TIMEOUT_MS          1000

/* 期望的芯片ID值 */
#define FT6336_CHIPID               0x64
#define FT6206_CHIPID               0x06
#define FT6236_CHIPID               0x36
#define FT6X36_VENDID               0x11

/**
 * @brief FT6336U驱动实例结构体
 */
struct esp_touch_ft6336u_s {
    i2c_port_t i2c_num;                          /*!< I2C端口号 */
    uint8_t device_address;                      /*!< 设备I2C地址 */
    esp_touch_ft6336u_config_t config;          /*!< 触摸配置 */
    uint8_t touch_points;                        /*!< 当前触摸点数 */
    esp_touch_point_t points[FT6336U_TOUCH_POINTS_MAX]; /*!< 触摸点数组 */
};

/**
 * @brief I2C设备扫描函数
 */
static esp_err_t ft6336u_i2c_scan(esp_touch_ft6336u_handle_t handle, uint8_t address)
{
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (address << 1) | I2C_MASTER_WRITE, true);
    i2c_master_stop(cmd);
    esp_err_t ret = i2c_master_cmd_begin(handle->i2c_num, cmd, pdMS_TO_TICKS(100));
    i2c_cmd_link_delete(cmd);
    return ret;
}

/**
 * @brief I2C写入函数
 */
static esp_err_t ft6336u_i2c_write(esp_touch_ft6336u_handle_t handle, uint8_t reg_addr, uint8_t *data, size_t len)
{
    ESP_RETURN_ON_FALSE(handle && data, ESP_ERR_INVALID_ARG, TAG, "无效参数");

    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    ESP_RETURN_ON_FALSE(cmd, ESP_ERR_NO_MEM, TAG, "创建I2C命令失败");
    
    esp_err_t result = ESP_OK;
    
    // 写入寄存器地址和数据
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (handle->device_address << 1) | I2C_MASTER_WRITE, true);
    i2c_master_write_byte(cmd, reg_addr, true);
    
    for (size_t i = 0; i < len; i++) {
        i2c_master_write_byte(cmd, data[i], true);
    }
    i2c_master_stop(cmd);
    
    result = i2c_master_cmd_begin(handle->i2c_num, cmd, pdMS_TO_TICKS(1000));
    i2c_cmd_link_delete(cmd);
    
    return result;
}

/**
 * @brief I2C读取函数 - 参考FT6X36驱动实现
 */
static esp_err_t ft6336u_i2c_read(esp_touch_ft6336u_handle_t handle, uint8_t reg_addr, uint8_t *data, size_t len)
{
    ESP_RETURN_ON_FALSE(handle && data, ESP_ERR_INVALID_ARG, TAG, "无效参数");

    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    ESP_RETURN_ON_FALSE(cmd, ESP_ERR_NO_MEM, TAG, "创建I2C命令失败");
    
    esp_err_t result = ESP_OK;
    
    // 写入寄存器地址
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (handle->device_address << 1) | I2C_MASTER_WRITE, true);
    i2c_master_write_byte(cmd, reg_addr, true);
    
    // 重新开始读取数据 
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd, (handle->device_address << 1) | I2C_MASTER_READ, true);
    
    if (len > 1) {
        i2c_master_read(cmd, data, len - 1, I2C_MASTER_ACK);
    }
    i2c_master_read_byte(cmd, data + len - 1, I2C_MASTER_NACK);
    i2c_master_stop(cmd);
    
    result = i2c_master_cmd_begin(handle->i2c_num, cmd, pdMS_TO_TICKS(1000));
    i2c_cmd_link_delete(cmd);
    
    return result;
}

esp_err_t esp_touch_ft6336u_new(const esp_touch_ft6336u_i2c_config_t *i2c_config,
                                const esp_touch_ft6336u_config_t *touch_config,
                                esp_touch_ft6336u_handle_t *handle)
{
    ESP_RETURN_ON_FALSE(i2c_config && touch_config && handle, ESP_ERR_INVALID_ARG, TAG, "无效参数");

    esp_err_t ret = ESP_OK;
    esp_touch_ft6336u_handle_t ft6336u = NULL;

    // 分配内存
    ft6336u = calloc(1, sizeof(struct esp_touch_ft6336u_s));
    ESP_RETURN_ON_FALSE(ft6336u, ESP_ERR_NO_MEM, TAG, "内存分配失败");

    // 保存配置
    ft6336u->i2c_num = i2c_config->i2c_num;
    ft6336u->device_address = i2c_config->device_address;
    memcpy(&ft6336u->config, touch_config, sizeof(esp_touch_ft6336u_config_t));

    // 配置I2C (如果还未安装)
    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = i2c_config->sda_gpio_num,
        .scl_io_num = i2c_config->scl_gpio_num,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = i2c_config->i2c_clk_hz,
    };
    
    // 尝试配置I2C参数
    ret = i2c_param_config(ft6336u->i2c_num, &conf);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "I2C参数配置失败，可能已配置: %s", esp_err_to_name(ret));
    }
    
    // 尝试安装I2C驱动，如果已安装则跳过
    ret = i2c_driver_install(ft6336u->i2c_num, conf.mode, 0, 0, 0);
    if (ret == ESP_ERR_INVALID_STATE) {
        ESP_LOGI(TAG, "I2C驱动已安装，复用现有驱动");
    } else if (ret != ESP_OK) {
        ESP_GOTO_ON_ERROR(ret, err, TAG, "I2C驱动安装失败");
    } else {
        ESP_LOGI(TAG, "I2C驱动安装成功");
    }

    // 配置GPIO
    if (ft6336u->config.rst_gpio_num >= 0) {
        gpio_config_t gpio_cfg = {
            .pin_bit_mask = BIT64(ft6336u->config.rst_gpio_num),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&gpio_cfg), err, TAG, "复位GPIO配置失败");
    }

    if (ft6336u->config.int_gpio_num >= 0) {
        gpio_config_t gpio_cfg = {
            .pin_bit_mask = BIT64(ft6336u->config.int_gpio_num),
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&gpio_cfg), err, TAG, "中断GPIO配置失败");
    }

    // 复位芯片
    ESP_GOTO_ON_ERROR(esp_touch_ft6336u_reset(ft6336u), err, TAG, "复位FT6336U失败");

    // 验证目标设备地址
    if (ft6336u_i2c_scan(ft6336u, ft6336u->device_address) != ESP_OK) {
        ESP_LOGW(TAG, "目标地址 0x%02X 无响应，请检查连接", ft6336u->device_address);
    }

    // 验证芯片ID
    uint8_t chip_id = 0;
    ret = ft6336u_i2c_read(ft6336u, FT6336U_CHIPID, &chip_id, 1);
    if (ret == ESP_OK) {
        if (chip_id == FT6336_CHIPID || chip_id == FT6206_CHIPID || chip_id == FT6236_CHIPID) {
            ESP_LOGI(TAG, "✅ FT6X36系列芯片检测成功 (ID: 0x%02X)", chip_id);
        } else {
            ESP_LOGW(TAG, "⚠️ 芯片ID不匹配: 0x%02X", chip_id);
        }
    } else {
        ESP_LOGW(TAG, "⚠️ 芯片ID读取失败: %s", esp_err_to_name(ret));
    }
    
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "⚠️ I2C通信失败，请检查硬件连接");
    } else {
        // 应用默认灵敏度设置 (等级4)
        esp_touch_ft6336u_set_sensitivity(ft6336u, 4);
    }

    *handle = ft6336u;
    ESP_LOGI(TAG, "FT6336U触摸驱动初始化成功");
    return ESP_OK;

err:
    if (ft6336u) {
        free(ft6336u);
    }
    return ret;
}

esp_err_t esp_touch_ft6336u_del(esp_touch_ft6336u_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "无效句柄");

    // 注意：不卸载I2C驱动，因为可能被其他组件使用
    ESP_LOGI(TAG, "FT6336U触摸驱动删除（保留I2C驱动）");

    // 释放内存
    free(handle);

    ESP_LOGI(TAG, "FT6336U触摸驱动已删除");
    return ESP_OK;
}

esp_err_t esp_touch_ft6336u_reset(esp_touch_ft6336u_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "无效句柄");

    if (handle->config.rst_gpio_num >= 0) {
        ESP_RETURN_ON_ERROR(gpio_set_level(handle->config.rst_gpio_num, 0), TAG, "设置复位GPIO低电平失败");
        vTaskDelay(pdMS_TO_TICKS(10));
        ESP_RETURN_ON_ERROR(gpio_set_level(handle->config.rst_gpio_num, 1), TAG, "设置复位GPIO高电平失败");
        vTaskDelay(pdMS_TO_TICKS(200));
    }

    ESP_LOGI(TAG, "FT6336U复位完成");
    return ESP_OK;
}

esp_err_t esp_touch_ft6336u_read_data(esp_touch_ft6336u_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "无效句柄");

    uint8_t data[15];
    
    // 读取触摸数据 - 使用FT6X36标准寄存器地址0x02
    esp_err_t ret = ft6336u_i2c_read(handle, 0x02, data, sizeof(data));
    if (ret != ESP_OK) {
        // 降低错误日志级别，避免频繁输出
        static uint32_t error_count = 0;
        error_count++;
        if (error_count % 10 == 1) { // 每10次错误只打印一次
            ESP_LOGW(TAG, "I2C读取失败(错误次数:%lu)，地址:0x%02X，错误:%s", 
                     error_count, handle->device_address, esp_err_to_name(ret));
            if (error_count == 1) {
                ESP_LOGW(TAG, "建议检查：1)I2C连线 2)触摸芯片电源 3)I2C地址配置");
            }
        }
        return ret;
    }

    // 解析触摸点数量
    uint8_t touch_points = data[0] & 0x0F;
    if (touch_points > FT6336U_TOUCH_POINTS_MAX) {
        touch_points = FT6336U_TOUCH_POINTS_MAX;
    }

    // 清除之前的触摸点
    handle->touch_points = 0;
    memset(handle->points, 0, sizeof(handle->points));

    // 解析触摸点坐标
    for (int i = 0; i < touch_points && i < FT6336U_TOUCH_POINTS_MAX; i++) {
        uint16_t x = ((data[1 + i * 6] & 0x0F) << 8) | data[2 + i * 6];
        uint16_t y = ((data[3 + i * 6] & 0x0F) << 8) | data[4 + i * 6];
        uint8_t event = (data[1 + i * 6] >> 6) & 0x03;

        if (event == 0 || event == 2) { // 按下或接触
            handle->points[handle->touch_points].x = x;
            handle->points[handle->touch_points].y = y;
            handle->points[handle->touch_points].strength = data[5 + i * 6];
            handle->touch_points++;
        }
    }

    return ESP_OK;
}

bool esp_touch_ft6336u_get_coordinates(esp_touch_ft6336u_handle_t handle,
                                       esp_touch_point_t *points,
                                       uint8_t max_points,
                                       uint8_t *actual_points)
{
    ESP_RETURN_ON_FALSE(handle && points && actual_points, false, TAG, "无效参数");

    *actual_points = handle->touch_points > max_points ? max_points : handle->touch_points;

    for (int i = 0; i < *actual_points; i++) {
        uint16_t x = handle->points[i].x;
        uint16_t y = handle->points[i].y;

        // 应用坐标变换
        if (handle->config.swap_xy) {
            uint16_t temp = x;
            x = y;
            y = temp;
        }

        if (handle->config.mirror_x) {
            x = handle->config.x_max - x;
        }

        if (handle->config.mirror_y) {
            y = handle->config.y_max - y;
        }

        // 确保坐标在有效范围内
        if (x > handle->config.x_max) x = handle->config.x_max;
        if (y > handle->config.y_max) y = handle->config.y_max;

        points[i].x = x;
        points[i].y = y;
        points[i].strength = handle->points[i].strength;
    }

    return *actual_points > 0;
}

esp_err_t esp_touch_ft6336u_set_sensitivity(esp_touch_ft6336u_handle_t handle, uint8_t sensitivity)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "无效句柄");
    ESP_RETURN_ON_FALSE(sensitivity >= 1 && sensitivity <= 5, ESP_ERR_INVALID_ARG, TAG, "灵敏度等级必须在1-5之间");

    // 根据灵敏度等级设置不同的参数
    uint8_t touch_threshold, peak_threshold, cal_threshold, water_threshold, temp_threshold, active_period;
    
    switch (sensitivity) {
        case 1: // 最不敏感
            touch_threshold = 45;
            peak_threshold = 60;
            cal_threshold = 25;
            water_threshold = 120;
            temp_threshold = 35;
            active_period = 18;
            break;
        case 2: // 较不敏感
            touch_threshold = 35;
            peak_threshold = 50;
            cal_threshold = 22;
            water_threshold = 100;
            temp_threshold = 30;
            active_period = 16;
            break;
        case 3: // 中等敏感 (默认)
            touch_threshold = 30;
            peak_threshold = 40;
            cal_threshold = 20;
            water_threshold = 80;
            temp_threshold = 25;
            active_period = 14;
            break;
        case 4: // 较敏感
            touch_threshold = 22;
            peak_threshold = 30;
            cal_threshold = 16;
            water_threshold = 60;
            temp_threshold = 22;
            active_period = 12;
            break;
        case 5: // 最敏感
            touch_threshold = 18;
            peak_threshold = 25;
            cal_threshold = 14;
            water_threshold = 50;
            temp_threshold = 18;
            active_period = 10;
            break;
        default:
            return ESP_ERR_INVALID_ARG;
    }
    
    // 应用所有参数设置
    esp_err_t ret = ESP_OK;
    ret |= ft6336u_i2c_write(handle, FT6336U_ID_G_THGROUP, &touch_threshold, 1);
    ret |= ft6336u_i2c_write(handle, FT6336U_ID_G_THPEAK, &peak_threshold, 1);
    ret |= ft6336u_i2c_write(handle, FT6336U_ID_G_THCAL, &cal_threshold, 1);
    ret |= ft6336u_i2c_write(handle, FT6336U_ID_G_THWATER, &water_threshold, 1);
    ret |= ft6336u_i2c_write(handle, FT6336U_ID_G_THTEMP, &temp_threshold, 1);
    ret |= ft6336u_i2c_write(handle, FT6336U_ID_G_PERIODACTIVE, &active_period, 1);
    
    vTaskDelay(pdMS_TO_TICKS(50)); // 等待设置生效
    
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "✅ 触摸灵敏度等级 %d 设置成功", sensitivity);
    } else {
        ESP_LOGW(TAG, "⚠️ 触摸灵敏度设置失败");
    }
    
    return ret;
} 