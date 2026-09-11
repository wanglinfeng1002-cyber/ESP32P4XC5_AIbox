#include "reminder_platform.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"

int xiaozhi_time_get(struct sys_time *st) {
    time_t now = time(NULL);
    struct tm tm_now;
    // 与 XL 首页使用同一时基；沿用 OTA 已施加时区偏移的时间，不再重复加八小时。
    if (!localtime_r(&now, &tm_now) || tm_now.tm_year < 125) return -1;
    *st = (struct sys_time){tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                           tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec};
    return 0;
}

int syscfg_write(int id, const void *data, int length) {
    (void)id;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("xz_reminder", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_blob(handle, "records_v1", data, length);
        if (err == ESP_OK) err = nvs_commit(handle);
        nvs_close(handle);
    }
    if (err != ESP_OK) ESP_LOGE("Reminder", "保存提醒失败：%s", esp_err_to_name(err));
    return err == ESP_OK ? length : -1;
}

int syscfg_read(int id, void *data, int length) {
    (void)id;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("xz_reminder", NVS_READONLY, &handle);
    if (err != ESP_OK) return -1;
    size_t size = length;
    err = nvs_get_blob(handle, "records_v1", data, &size);
    nvs_close(handle);
    return err == ESP_OK ? (int)size : -1;
}

int sys_timer_add(void *arg, void (*callback)(void *), int milliseconds) {
    esp_timer_handle_t timer;
    esp_timer_create_args_t cfg = {.callback = callback, .arg = arg, .name = "reminder_check"};
    ESP_ERROR_CHECK(esp_timer_create(&cfg, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, milliseconds * 1000));
    return 1;
}
