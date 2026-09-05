#include "app_usb.h"
#include "freertos/queue.h"
#include "string.h"

void tud_hid_report_complete_cb(uint8_t itf, const uint8_t *report, uint16_t len);
static hid_report_t queue_data[10];
static unsigned head, used;
static bool mounted, suspended, busy, reject_send;
static int64_t now;
static unsigned sent;
static uint8_t last_report[64];
static uint16_t last_size;
#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)

QueueHandle_t xQueueCreate(unsigned count, unsigned size)
{
    return count == 10 && size == sizeof(hid_report_t) ? queue_data : NULL;
}
int xQueueSend(QueueHandle_t queue, const void *data, unsigned wait)
{
    (void)queue; (void)wait;
    if (used == 10) return 0;
    memcpy(&queue_data[(head + used++) % 10], data, sizeof(hid_report_t));
    return 1;
}
int xQueueReceive(QueueHandle_t queue, void *data, unsigned wait)
{
    (void)queue; (void)wait;
    if (!used) return 0;
    memcpy(data, &queue_data[head], sizeof(hid_report_t));
    head = (head + 1) % 10; used--;
    return 1;
}
void xQueueReset(QueueHandle_t queue) { (void)queue; head = used = 0; }
void vQueueDelete(QueueHandle_t queue) { xQueueReset(queue); }
int64_t esp_timer_get_time(void) { return now; }
bool tud_mounted(void) { return mounted; }
bool tud_suspended(void) { return suspended; }
bool tud_hid_n_ready(uint8_t instance) { (void)instance; return mounted && !suspended && !busy; }
bool tud_hid_n_report(uint8_t instance, uint8_t id, const void *data, uint16_t len)
{
    (void)instance;
    if (reject_send || busy || len + 1 > sizeof(last_report)) return false;
    last_report[0] = id;
    memcpy(last_report + 1, data, len);
    last_size = len + 1;
    sent++; busy = true;
    return true;
}
static void complete(void)
{
    busy = false;
    tud_hid_report_complete_cb(0, last_report, last_size);
}
static unsigned pressed(void) { return last_report[1]; }

int run_hid_tests(void)
{
    hid_report_t down = {.report_id = REPORT_ID_TOUCH};
    down.touch_report.cnt = 1;
    down.touch_report.data[0].press_down = 1;
    hid_report_t up = {.report_id = REPORT_ID_TOUCH};
    CHECK(app_hid_init() == ESP_OK);
    CHECK(tinyusb_hid_touch_report(&down));
    app_hid_poll(); CHECK(sent == 0);
    mounted = true;
    app_hid_poll(); CHECK(sent == 1 && !pressed());
    app_hid_poll(); CHECK(sent == 1);
    complete(); app_hid_poll(); CHECK(sent == 2 && pressed());
    complete(); app_hid_poll(); CHECK(sent == 2);
    CHECK(tinyusb_hid_touch_report(&up));
    reject_send = true;
    app_hid_poll(); CHECK(sent == 2);
    reject_send = false;
    app_hid_poll(); CHECK(sent == 3 && !pressed());
    now = 2000000;
    app_hid_poll(); CHECK(sent == 3);
    busy = false;
    app_hid_poll(); CHECK(sent == 4 && !pressed());
    complete();
    for (unsigned i = 0; i < 10; ++i) CHECK(tinyusb_hid_touch_report(&down));
    CHECK(!tinyusb_hid_touch_report(&up));
    app_hid_poll(); CHECK(pressed());
    CHECK(tinyusb_hid_touch_report(&up));
    for (unsigned i = 0; i < 10; ++i) { complete(); app_hid_poll(); }
    CHECK(!pressed()); complete();
    suspended = true; app_hid_poll();
    CHECK(tinyusb_hid_touch_report(&down));
    suspended = false; app_hid_poll(); CHECK(!pressed());
    complete(); app_hid_poll(); CHECK(pressed()); complete();
    mounted = false; app_hid_poll();
    CHECK(tinyusb_hid_touch_report(&up));
    mounted = true; app_hid_poll(); CHECK(!pressed());
    complete(); app_hid_poll(); CHECK(!pressed()); complete();
    app_hid_deinit();
    return 0;
}
