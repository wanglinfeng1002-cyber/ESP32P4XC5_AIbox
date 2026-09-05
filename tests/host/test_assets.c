#include "app_assets.h"
#include "esp_heap_caps.h"
#include "wear_levelling.h"
#include "freertos/semphr.h"
#include "string.h"

static uint8_t flash[16384], sector[4096], input[4096], output[4096];
static unsigned reads, writes, erases, allocations;
static bool locked, fail_read, fail_allocate;
#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)
const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label)
{
    (void)type; (void)subtype; (void)label;
    static esp_partition_t partition;
    return &partition;
}
esp_err_t wl_mount(const esp_partition_t *partition, wl_handle_t *handle)
{ (void)partition; *handle = 1; return ESP_OK; }
esp_err_t wl_unmount(wl_handle_t handle) { (void)handle; return ESP_OK; }
size_t wl_size(wl_handle_t handle) { (void)handle; return sizeof(flash); }
size_t wl_sector_size(wl_handle_t handle) { (void)handle; return sizeof(sector); }
void *heap_caps_malloc(size_t size, unsigned caps)
{ (void)caps; allocations++; return !fail_allocate && size == sizeof(sector) ? sector : NULL; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { locked = false; return &locked; }
int xSemaphoreTake(SemaphoreHandle_t lock, TickType_t ticks)
{ (void)lock; (void)ticks; if (locked) return 0; locked = true; return 1; }
void xSemaphoreGive(SemaphoreHandle_t lock) { (void)lock; locked = false; }
void vSemaphoreDelete(SemaphoreHandle_t lock) { (void)lock; locked = false; }
esp_err_t wl_read(wl_handle_t handle, size_t address, void *buffer, size_t size)
{
    (void)handle;
    if (fail_read || address > sizeof(flash) || size > sizeof(flash) - address) return ESP_FAIL;
    reads++; memcpy(buffer, flash + address, size); return ESP_OK;
}
esp_err_t wl_write(wl_handle_t handle, size_t address, const void *buffer, size_t size)
{
    (void)handle;
    if (address > sizeof(flash) || size > sizeof(flash) - address) return ESP_FAIL;
    writes++; memcpy(flash + address, buffer, size); return ESP_OK;
}
esp_err_t wl_erase_range(wl_handle_t handle, size_t address, size_t size)
{
    (void)handle;
    if (address % sizeof(sector) || size != sizeof(sector) || address > sizeof(flash) - size) return ESP_FAIL;
    erases++; memset(flash + address, 0xff, size); return ESP_OK;
}

int run_assets_tests(void)
{
    fail_allocate = true;
    CHECK(app_assets_init() == ESP_ERR_NO_MEM && !app_assets_msc_ready());
    fail_allocate = false;
    CHECK(app_assets_init() == ESP_OK && app_assets_msc_ready());
    CHECK(app_assets_msc_block_count() == 4 && app_assets_msc_block_size() == 4096);
    memset(flash, 0xa5, sizeof(flash)); memset(input, 0x3c, sizeof(input));
    CHECK(app_assets_msc_write(1, 0, input, sizeof(input)) == ESP_OK);
    CHECK(reads == 0 && erases == 1 && writes == 1 && allocations == 2);
    CHECK(app_assets_msc_write(0, 4090, input, 20) == ESP_OK);
    CHECK(flash[4089] == 0xa5 && flash[4090] == 0x3c && flash[4096] == 0x3c);
    unsigned previous = erases;
    CHECK(app_assets_msc_write(0, 4090, input, 20) == ESP_OK && erases == previous);
    CHECK(app_assets_msc_read(0, 4090, output, 20) == ESP_OK && memcmp(input, output, 20) == 0);
    CHECK(app_assets_msc_write(UINT32_MAX, 0, input, 1) == ESP_ERR_INVALID_SIZE);
    CHECK(app_assets_msc_read(UINT32_MAX, 0, output, 1) == ESP_ERR_INVALID_SIZE);
    CHECK(app_assets_msc_write(3, 4095, input, 2) == ESP_ERR_INVALID_SIZE);
    CHECK(app_assets_msc_read(0, 4096, output, 1) == ESP_ERR_INVALID_SIZE);
    fail_read = true;
    CHECK(app_assets_msc_write(0, 10, input, 1) == ESP_FAIL && !locked);
    fail_read = false;
    CHECK(app_assets_msc_write(0, 10, input, 1) == ESP_OK && !locked && allocations == 2);
    return 0;
}
