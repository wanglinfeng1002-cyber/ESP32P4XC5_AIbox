#include "app_init.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "nvs_flash.h"

static const char *TAG = "app_init";

esp_err_t app_nvs_init(void) {
  ESP_LOGI(TAG, "💾 初始化 NVS...");
  esp_err_t ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
      ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_LOGW(TAG, "⚠️ NVS 需要擦除后重新初始化: %s", esp_err_to_name(ret));
    ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "❌ 擦除 NVS 失败");
    ret = nvs_flash_init();
  }
  ESP_RETURN_ON_ERROR(ret, TAG, "❌ 初始化 NVS 失败");
  ESP_LOGI(TAG, "✅ NVS 初始化完成");
  return ESP_OK;
}

esp_err_t app_hosted_wifi_init(void) {
#if CONFIG_P4_HOSTED_C5_BOOT_RELEASE_GPIO >= 0
  // 🔓 释放 C5 的 BOOT/GPIO28 下载 Strap。必须在 esp_hosted_init() 之前完成：
  //    ESP_HOSTED_SLAVE_RESET_ON_EVERY_HOST_BOOTUP=y 会在传输层初始化时复位
  //    C5，此时 Strap 若不是高电平，C5 会停在下载模式而不是跑 network_adapter。
  //    正因如此本工程去掉了 esp_hosted 的自动构造入口（见根 CMakeLists.txt）。
  const gpio_num_t boot_gpio = (gpio_num_t)CONFIG_P4_HOSTED_C5_BOOT_RELEASE_GPIO;
  const gpio_config_t boot_cfg = {
      .pin_bit_mask = 1ULL << boot_gpio,
      .mode = GPIO_MODE_OUTPUT,
      .pull_up_en = GPIO_PULLUP_DISABLE,
      .pull_down_en = GPIO_PULLDOWN_DISABLE,
      .intr_type = GPIO_INTR_DISABLE,
  };
  ESP_RETURN_ON_ERROR(gpio_config(&boot_cfg), TAG, "❌ 配置 C5 BOOT 控制脚失败");
  ESP_RETURN_ON_ERROR(gpio_set_level(boot_gpio, 1), TAG, "❌ 释放 C5 BOOT 脚失败");
  ESP_LOGI(TAG, "🔓 已释放 C5 BOOT/GPIO28：P4 IO%d=1", boot_gpio);
#else
  ESP_LOGW(TAG, "⚠️ 未配置 C5 BOOT 控制脚，C5 启动模式由外部电路决定");
#endif

  ESP_LOGI(TAG, "📡 启动 ESP-Hosted SDIO 传输层...");
  const esp_err_t err = esp_hosted_init();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "❌ esp_hosted_init 失败: %s（检查 C5 是否已烧录 network_adapter）",
             esp_err_to_name(err));
    return err;
  }
  ESP_LOGI(TAG, "✅ ESP-Hosted 已就绪");
  return ESP_OK;
}
