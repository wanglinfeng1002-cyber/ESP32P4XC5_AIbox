// -*- coding: utf-8 -*-
// AXP2101 中断测试：I2C 读写回调与芯片识别沿用摄像头分支的 pmu_axp2101.cpp，
// 删除了 ALDO2/3/4 供电配置——本分支不对任何电源轨写电压/使能。
#include "pmu_axp2101.h"
#include "board_gpio_isr.h"

#include <string.h>

#include "REG/AXP2101Constants.h"
#include "XPowersLib.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "PMU";

#define PMU_I2C_PORT            I2C_NUM_1
#define PMU_I2C_ADDR            0x34
#define PMU_I2C_FREQ_HZ         400000
#define PMU_I2C_TIMEOUT_MS      100

#define PMU_IRQ_TASK_STACK      4096
#define PMU_IRQ_TASK_PRIO       5
#define PMU_IRQ_HEARTBEAT_MS    5000    // 无中断时的心跳，顺带兜底轮询状态寄存器

static i2c_master_bus_handle_t s_bus = NULL;
static i2c_master_dev_handle_t s_dev = NULL;
static XPowersAXP2101 *s_pmu = nullptr;
static TaskHandle_t s_irq_task = NULL;
static gpio_num_t s_irq_gpio = GPIO_NUM_NC;
// XPowers 的状态读取/清除接口不返回 I2C 错误，由底层回调记录本轮失败。
static esp_err_t s_io_error = ESP_OK;

static int pmu_component_read(uint8_t dev_addr, uint8_t reg_addr, uint8_t *data, uint8_t len)
{
    if (s_dev == NULL || data == NULL || len == 0) {
        return -1;
    }
    esp_err_t ret = i2c_master_transmit_receive(s_dev, &reg_addr, 1, data, len, PMU_I2C_TIMEOUT_MS);
    if (ret != ESP_OK) {
        s_io_error = ret;
        ESP_LOGW(TAG, "⚠️ PMU 寄存器读取失败 addr=0x%02X reg=0x%02X len=%u err=%s",
                 dev_addr, reg_addr, len, esp_err_to_name(ret));
        return -1;
    }
    return 0;
}

static int pmu_component_write(uint8_t dev_addr, uint8_t reg_addr, uint8_t *data, uint8_t len)
{
    if (s_dev == NULL || data == NULL || len == 0) {
        return -1;
    }
    uint8_t buffer[17] = {0};
    if (len + 1 > sizeof(buffer)) {
        ESP_LOGE(TAG, "❌ PMU 寄存器写入长度过大 addr=0x%02X reg=0x%02X len=%u", dev_addr, reg_addr, len);
        return -1;
    }
    buffer[0] = reg_addr;
    memcpy(&buffer[1], data, len);
    esp_err_t ret = i2c_master_transmit(s_dev, buffer, len + 1, PMU_I2C_TIMEOUT_MS);
    if (ret != ESP_OK) {
        s_io_error = ret;
        ESP_LOGE(TAG, "❌ PMU 寄存器写入失败 addr=0x%02X reg=0x%02X len=%u err=%s",
                 dev_addr, reg_addr, len, esp_err_to_name(ret));
        return -1;
    }
    return 0;
}

// 只读打印，不改任何输出
static void pmu_dump_status(void)
{
    ESP_LOGI(TAG, "📊 ===== AXP2101 电源状态（只读，本分支不改电压）=====");
    ESP_LOGI(TAG, "📊 DCDC1=%s %umV | DCDC2=%s %umV | DCDC3=%s %umV | DCDC4=%s %umV",
             s_pmu->isEnableDC1() ? "开" : "关", s_pmu->getDC1Voltage(),
             s_pmu->isEnableDC2() ? "开" : "关", s_pmu->getDC2Voltage(),
             s_pmu->isEnableDC3() ? "开" : "关", s_pmu->getDC3Voltage(),
             s_pmu->isEnableDC4() ? "开" : "关", s_pmu->getDC4Voltage());
    ESP_LOGI(TAG, "📊 ALDO1=%s %umV | ALDO2=%s %umV | ALDO3=%s %umV | ALDO4=%s %umV",
             s_pmu->isEnableALDO1() ? "开" : "关", s_pmu->getALDO1Voltage(),
             s_pmu->isEnableALDO2() ? "开" : "关", s_pmu->getALDO2Voltage(),
             s_pmu->isEnableALDO3() ? "开" : "关", s_pmu->getALDO3Voltage(),
             s_pmu->isEnableALDO4() ? "开" : "关", s_pmu->getALDO4Voltage());
    ESP_LOGI(TAG, "📊 VBUS=%s %umV | 电池=%s %umV %d%% | %s",
             s_pmu->isVbusIn() ? "在" : "无", s_pmu->getVbusVoltage(),
             s_pmu->isBatteryConnect() ? "在" : "无", s_pmu->getBattVoltage(), s_pmu->getBatteryPercent(),
             s_pmu->isCharging() ? "🔌 充电中" : "未充电");
    ESP_LOGI(TAG, "📊 =================================================");
}

// 把 INTSTS1~3 的 24 位状态解码成可读文本
static void pmu_decode_irq(uint32_t status, char *out, size_t out_len)
{
    struct {
        bool (XPowersAXP2101::*fn)(void);
        const char *name;
    } const table[] = {
        { &XPowersAXP2101::isPekeyShortPressIrq, "按键短按" },
        { &XPowersAXP2101::isPekeyLongPressIrq,  "按键长按" },
        { &XPowersAXP2101::isPekeyNegativeIrq,   "按键按下(下降沿)" },
        { &XPowersAXP2101::isPekeyPositiveIrq,   "按键松开(上升沿)" },
        { &XPowersAXP2101::isVbusInsertIrq,      "VBUS 插入" },
        { &XPowersAXP2101::isVbusRemoveIrq,      "VBUS 拔出" },
        { &XPowersAXP2101::isBatInsertIrq,       "电池插入" },
        { &XPowersAXP2101::isBatRemoveIrq,       "电池拔出" },
        { &XPowersAXP2101::isBatChagerStartIrq,  "开始充电" },
        { &XPowersAXP2101::isBatChagerDoneIrq,   "充电完成" },
        { &XPowersAXP2101::isBatOverVoltageIrq,  "电池过压" },
        { &XPowersAXP2101::isChagerOverTimeoutIrq, "充电超时" },
        { &XPowersAXP2101::isBatDieOverTemperatureIrq, "芯片过温" },
        { &XPowersAXP2101::isLdoOverCurrentIrq,  "LDO 过流" },
        { &XPowersAXP2101::isBatfetOverCurrentIrq, "BATFET 过流" },
        { &XPowersAXP2101::isWdtExpireIrq,       "看门狗超时" },
        { &XPowersAXP2101::isGaugeWdtTimeoutIrq, "电量计看门狗" },
        { &XPowersAXP2101::isBatChargerOverTemperatureIrq,  "充电电池过温" },
        { &XPowersAXP2101::isBatChargerUnderTemperatureIrq, "充电电池欠温" },
        { &XPowersAXP2101::isBatWorkOverTemperatureIrq,     "放电电池过温" },
        { &XPowersAXP2101::isBatWorkUnderTemperatureIrq,    "放电电池欠温" },
    };
    (void)status;
    size_t n = 0;
    out[0] = '\0';
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
        if ((s_pmu->*table[i].fn)()) {
            n += snprintf(out + n, out_len - n, "%s%s", n ? "、" : "", table[i].name);
            if (n >= out_len) {
                break;
            }
        }
    }
    if (out[0] == '\0') {
        snprintf(out, out_len, "（无已知标志）");
    }
}

static void IRAM_ATTR pmu_irq_isr(void *arg)
{
    (void)arg;
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_irq_task, &woken);
    portYIELD_FROM_ISR(woken);
}

static void pmu_irq_task(void *arg)
{
    (void)arg;
    uint32_t count = 0;
    while (true) {
        const bool got = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(PMU_IRQ_HEARTBEAT_MS)) > 0;
        const int level = gpio_get_level(s_irq_gpio);

        if (!got) {
            // 心跳：IRQ 脚若一直为低而没进过 ISR，说明边沿丢了或电平型中断被卡住，顺手读一次状态
            if (level == 0) {
                ESP_LOGW(TAG, "⏰ 心跳：AXP_IRQ(IO%d) 仍为低但未收到 GPIO 中断，兜底读取状态", s_irq_gpio);
            } else {
                ESP_LOGI(TAG, "⏰ 心跳：无中断，AXP_IRQ(IO%d)=%d（空闲应为 1）", s_irq_gpio, level);
                continue;
            }
        }

        s_io_error = ESP_OK;
        const uint32_t status = (uint32_t)s_pmu->getIrqStatus();
        if (s_io_error != ESP_OK) {
            ESP_LOGE(TAG, "读取 AXP 中断状态失败，本轮不生成中断验收证据：%s", esp_err_to_name(s_io_error));
            continue;
        }
        char text[256];
        pmu_decode_irq(status, text, sizeof(text));
        // 轮询也能读到按键状态，必须标明来源，避免把寄存器响应误判为 IRQ 引脚连通。
        ESP_LOGI(TAG, "📡 中断 #%lu：INTSTS=0x%06lX → %s（IRQ 脚=%d，来源=%s）",
                 (unsigned long)++count, (unsigned long)status, text, level,
                 got ? "GPIO中断" : "兜底轮询");
        s_io_error = ESP_OK;
        s_pmu->clearIrqStatus();
        if (s_io_error != ESP_OK) {
            ESP_LOGE(TAG, "清除 AXP 中断状态失败，本轮不生成电平恢复证据：%s", esp_err_to_name(s_io_error));
            continue;
        }
        // 清完状态后 IRQ 脚应回到高电平；仍为低说明还有未处理/未使能解码的标志
        vTaskDelay(pdMS_TO_TICKS(2));
        ESP_LOGI(TAG, "   清除后 AXP_IRQ=%d", gpio_get_level(s_irq_gpio));
    }
}

extern "C" esp_err_t axp2101_irq_test_start(gpio_num_t sda, gpio_num_t scl, gpio_num_t irq_gpio)
{
    ESP_RETURN_ON_FALSE(s_bus == NULL, ESP_ERR_INVALID_STATE, TAG, "已初始化");
    s_irq_gpio = irq_gpio;

    // 1. I2C 总线 + 设备
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = PMU_I2C_PORT,
        .sda_io_num = sda,
        .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags = { .enable_internal_pullup = 1, .allow_pd = 0 },
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_bus), TAG, "创建 I2C%d 总线失败", PMU_I2C_PORT);
    ESP_LOGI(TAG, "I2C%d 总线已创建：SDA=IO%d SCL=IO%d，用于 AXP2101", PMU_I2C_PORT, sda, scl);

    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = PMU_I2C_ADDR;
    dev_cfg.scl_speed_hz = PMU_I2C_FREQ_HZ;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev), TAG, "添加 AXP2101 设备失败");
    vTaskDelay(pdMS_TO_TICKS(50));

    // 2. 识别芯片（不调用 XPowersLib::init()，它会顺带改 TS/充电等配置）
    s_pmu = new XPowersAXP2101(PMU_I2C_ADDR, pmu_component_read, pmu_component_write);
    ESP_RETURN_ON_FALSE(s_pmu, ESP_ERR_NO_MEM, TAG, "AXP2101 对象创建失败");
    const uint8_t chip_id = s_pmu->getChipID();
    if (chip_id != XPOWERS_AXP2101_CHIP_ID && chip_id != XPOWERS_AXP2101_CHIP_ID_2) {
        ESP_LOGE(TAG, "❌ AXP2101 芯片识别失败，读取ID=0x%02X（期望 0x%02X）", chip_id, XPOWERS_AXP2101_CHIP_ID);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "🔧 AXP2101 芯片 ID: 0x%02X", chip_id);
    pmu_dump_status();

    // 3. 中断源：先全关并清掉残留状态，再只打开测试关心的几类
    s_io_error = ESP_OK;
    ESP_RETURN_ON_FALSE(s_pmu->disableIRQ(XPOWERS_AXP2101_ALL_IRQ), ESP_FAIL, TAG, "关闭旧 IRQ 使能失败");
    s_pmu->clearIrqStatus();
    ESP_RETURN_ON_ERROR(s_io_error, TAG, "清除旧 AXP 中断状态失败");
    const uint64_t irq_mask = XPOWERS_AXP2101_PKEY_SHORT_IRQ | XPOWERS_AXP2101_PKEY_LONG_IRQ |
                              XPOWERS_AXP2101_PKEY_NEGATIVE_IRQ | XPOWERS_AXP2101_PKEY_POSITIVE_IRQ |
                              XPOWERS_AXP2101_VBUS_INSERT_IRQ | XPOWERS_AXP2101_VBUS_REMOVE_IRQ |
                              XPOWERS_AXP2101_BAT_INSERT_IRQ | XPOWERS_AXP2101_BAT_REMOVE_IRQ |
                              XPOWERS_AXP2101_BAT_CHG_START_IRQ | XPOWERS_AXP2101_BAT_CHG_DONE_IRQ;
    ESP_RETURN_ON_FALSE(s_pmu->enableIRQ(irq_mask), ESP_FAIL, TAG, "写 IRQ 使能寄存器失败");
    ESP_LOGI(TAG, "已使能中断：按键短按/长按/按下/松开、VBUS 插拔、电池插拔、充电开始/完成");

    // 4. AXP_IRQ 脚：开漏低有效，上拉 + 下降沿触发；ISR 只发通知，读寄存器在任务里做
    gpio_config_t irq_cfg = {};   // C++ 下用值初始化，避免 hys_ctrl_mode 等新成员的缺省告警
    irq_cfg.pin_bit_mask = 1ULL << irq_gpio;
    irq_cfg.mode = GPIO_MODE_INPUT;
    irq_cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    irq_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    irq_cfg.intr_type = GPIO_INTR_NEGEDGE;
    ESP_RETURN_ON_ERROR(gpio_config(&irq_cfg), TAG, "配置 AXP_IRQ 脚失败");
    ESP_RETURN_ON_ERROR(board_gpio_isr_ensure(), TAG, "安装 GPIO 中断服务失败");
    if (xTaskCreate(pmu_irq_task, "pmu_irq", PMU_IRQ_TASK_STACK, NULL, PMU_IRQ_TASK_PRIO, &s_irq_task) != pdPASS) {
        ESP_LOGE(TAG, "创建 AXP 中断任务失败");
        return ESP_ERR_NO_MEM;
    }
    esp_err_t add_ret = gpio_isr_handler_add(irq_gpio, pmu_irq_isr, NULL);
    if (add_ret != ESP_OK) {
        gpio_intr_disable(irq_gpio);
        vTaskDelete(s_irq_task);
        s_irq_task = NULL;
        ESP_LOGE(TAG, "注册 AXP_IRQ 中断失败：%s", esp_err_to_name(add_ret));
        return add_ret;
    }

    ESP_LOGI(TAG, "🔔 AXP2101 中断测试就绪：AXP_IRQ=IO%d 当前电平=%d。按一下电源键 / 插拔 USB 看是否打印中断",
             irq_gpio, gpio_get_level(irq_gpio));
    return ESP_OK;
}

i2c_master_bus_handle_t pmu_axp2101_get_i2c_bus(void)
{
    return s_bus;
}
