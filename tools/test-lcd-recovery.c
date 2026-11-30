// 本文件由 test-lcd-recovery.py 注入实际显示源码后，在主机上编译运行。
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 1
#define ESP_ERR_TIMEOUT 2
#define ESP_ERR_INVALID_ARG 3
#define ESP_ERR_INVALID_SIZE 4
#define IRAM_ATTR
#define ESP_IDF_VERSION_VAL(a,b,c) (((a)<<16)|((b)<<8)|(c))
#define ESP_IDF_VERSION ESP_IDF_VERSION_VAL(6,1,0)
#define ESP_RETURN_ON_FALSE(c,r,t,...) do { if (!(c)) return (r); } while (0)
#define ESP_GOTO_ON_FALSE(c,r,l,t,...) do { if (!(c)) { ret=(r); goto l; } } while (0)
#define ESP_GOTO_ON_ERROR(e,l,t,...) do { esp_err_t result=(e); if (result) { ret=result; goto l; } } while (0)
#define ESP_RETURN_ON_ERROR(e,t,...) do { esp_err_t result=(e); if (result) return result; } while (0)
static void mock_log(const char *tag, const char *format, ...) { (void)tag; (void)format; }
#define ESP_LOGE(t,...) mock_log(t,__VA_ARGS__)
#define ESP_LOGW(t,...) mock_log(t,__VA_ARGS__)
#define ESP_LOGI(t,...) mock_log(t,__VA_ARGS__)
static const char *esp_err_to_name(int error) { (void)error; return "模拟错误"; }
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define pdFALSE 0
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) ((uint32_t)(ms))
typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef int StaticSemaphore_t;
typedef void *SemaphoreHandle_t;
static TickType_t mock_ticks;
static uint64_t mock_us;
static TickType_t xTaskGetTickCount(void) { return mock_ticks; }
static void vTaskDelay(TickType_t ticks) { mock_ticks+=ticks; mock_us+=(uint64_t)ticks*1000; }
static int64_t esp_timer_get_time(void) { return (int64_t)mock_us; }
static SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *storage) { return storage; }
static void xSemaphoreGiveFromISR(SemaphoreHandle_t sem, BaseType_t *woken) { (void)sem; *woken=pdFALSE; }
static int xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks);

typedef void *esp_lcd_panel_handle_t;
typedef void *esp_lcd_panel_io_handle_t;
#define LCD_CMD_COLMOD 0x3A
#define LCD_CMD_SLPOUT 0x11
#define LCD_CMD_DISPON 0x29
static int mock_command_fail_at, mock_command_count;
static esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int command, const void *data, size_t bytes)
{
    (void)io; (void)command; (void)data; (void)bytes;
    ++mock_command_count;
    return mock_command_count==mock_command_fail_at ? ESP_FAIL : ESP_OK;
}
typedef int esp_lcd_dpi_panel_event_data_t;
typedef bool (*frame_cb_t)(esp_lcd_panel_handle_t, esp_lcd_dpi_panel_event_data_t *, void *);
typedef struct { frame_cb_t on_frame_buf_complete; } esp_lcd_dpi_panel_event_callbacks_t;
static frame_cb_t mock_frame_cb;
static bool mock_progress;
static int mock_scan, mock_requested, mock_fail, mock_writes, mock_flush_ready, mock_invalidations;
static int mock_dma_delay;
static int mock_clients, mock_buffers, mock_displays, mock_timers;
static _Alignas(128) uint8_t mock_fb[3][16384];
static size_t mock_fb_capacity = sizeof(mock_fb[0]);

static size_t heap_caps_get_allocated_size(void *ptr)
{
    assert(ptr == mock_fb[0] || ptr == mock_fb[1]);
    return mock_fb_capacity;
}

static esp_lcd_panel_handle_t mock_panel = (void *)(uintptr_t)1;

static int xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks)
{
    (void)sem;
    mock_ticks += ticks;
    mock_us += (uint64_t)ticks*1000;
    if (mock_progress && mock_frame_cb) {
        if (mock_dma_delay) --mock_dma_delay;
        else mock_scan = mock_requested;
        mock_frame_cb(mock_panel, NULL, NULL);
    }
    return pdTRUE;
}

static esp_err_t esp_lcd_dpi_panel_get_frame_buffer(esp_lcd_panel_handle_t panel, unsigned count, ...)
{
    (void)panel;
    va_list args;
    va_start(args, count);
    for (unsigned i=0; i<count; ++i) *va_arg(args, void **) = mock_fb[i];
    va_end(args);
    return ESP_OK;
}
static esp_err_t esp_lcd_dpi_panel_register_event_callbacks(esp_lcd_panel_handle_t panel,
    const esp_lcd_dpi_panel_event_callbacks_t *callbacks, void *user)
{
    (void)panel; (void)user;
    if (mock_fail==5 && callbacks->on_frame_buf_complete) return ESP_FAIL;
    mock_frame_cb=callbacks->on_frame_buf_complete;
    return ESP_OK;
}
static esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x1, int y1, int x2, int y2, const void *pixels)
{
    (void)panel; (void)x1; (void)y1; (void)x2; (void)y2;
    if (mock_fail==6) return ESP_FAIL;
    for (int i=0; i<3; ++i) if (pixels==mock_fb[i]) { mock_requested=i; mock_dma_delay=1; return ESP_OK; }
    assert(false);
    return ESP_FAIL;
}

typedef int ppa_srm_color_mode_t;
typedef int ppa_srm_rotation_angle_t;
typedef void *ppa_client_handle_t;
typedef struct { int oper_type, max_pending_trans_num; } ppa_client_config_t;
typedef struct {
    const void *buffer;
    size_t buffer_size;
    uint32_t pic_w, pic_h, block_w, block_h, block_offset_x, block_offset_y;
    int srm_cm;
} ppa_picture_t;
typedef struct { ppa_picture_t in, out; int rotation_angle; float scale_x, scale_y; int mode; } ppa_srm_oper_config_t;
enum { PPA_OPERATION_SRM, PPA_SRM_COLOR_MODE_RGB888, PPA_SRM_COLOR_MODE_RGB565,
       PPA_SRM_ROTATION_ANGLE_0, PPA_SRM_ROTATION_ANGLE_90, PPA_SRM_ROTATION_ANGLE_180,
       PPA_SRM_ROTATION_ANGLE_270, PPA_TRANS_MODE_BLOCKING };
static esp_err_t ppa_register_client(const ppa_client_config_t *cfg, ppa_client_handle_t *client)
{
    (void)cfg;
    if (mock_fail==1) return ESP_FAIL;
    ++mock_clients; *client=(void *)(uintptr_t)2; return ESP_OK;
}
static esp_err_t ppa_unregister_client(ppa_client_handle_t client) { (void)client; --mock_clients; return ESP_OK; }
static esp_err_t ppa_do_scale_rotate_mirror(ppa_client_handle_t client, const ppa_srm_oper_config_t *operation)
{
    (void)client;
    if (mock_fail==7) return ESP_FAIL;
    assert(operation->out.buffer!=mock_fb[mock_scan]);
    uint32_t width=operation->in.block_w, height=operation->in.block_h;
    if (operation->rotation_angle==PPA_SRM_ROTATION_ANGLE_90 ||
        operation->rotation_angle==PPA_SRM_ROTATION_ANGLE_270) {
        uint32_t temporary=width; width=height; height=temporary;
    }
    assert(operation->out.block_offset_x+width<=operation->out.pic_w);
    assert(operation->out.block_offset_y+height<=operation->out.pic_h);
    ++mock_writes;
    return ESP_OK;
}
static void *heap_caps_aligned_alloc(size_t alignment, size_t size, int caps)
{
    (void)alignment; (void)caps;
    if (mock_fail==2) return NULL;
    ++mock_buffers; return calloc(1,size);
}
static void heap_caps_free(void *memory) { if (memory) { --mock_buffers; free(memory); } }

typedef int lv_color_format_t;
typedef int lv_display_rotation_t;
enum { LV_COLOR_FORMAT_RGB565, LV_COLOR_FORMAT_RGB888, LV_DISPLAY_ROTATION_0,
       LV_DISPLAY_ROTATION_90, LV_DISPLAY_ROTATION_180, LV_DISPLAY_ROTATION_270,
       LV_DISPLAY_RENDER_MODE_DIRECT, LV_EVENT_RESOLUTION_CHANGED, LV_EVENT_INVALIDATE_AREA,
       LV_EVENT_REFR_REQUEST, LVGL_PORT_EVENT_DISPLAY };
#define LV_MIN(a,b) ((a)<(b)?(a):(b))
#define LV_MAX(a,b) ((a)>(b)?(a):(b))
typedef struct { int32_t x1,y1,x2,y2; } lv_area_t;
static uint32_t lv_area_get_width(const lv_area_t *area) { return area->x2-area->x1+1; }
static uint32_t lv_area_get_height(const lv_area_t *area) { return area->y2-area->y1+1; }
static uint32_t lv_area_get_size(const lv_area_t *area) { return lv_area_get_width(area)*lv_area_get_height(area); }
typedef int lv_event_t;
typedef void lv_obj_t;
typedef struct { struct { uint32_t stride; } header; } lv_draw_buf_t;
typedef struct { int32_t w,h; int rotation, bpp; void *pixels; lv_draw_buf_t draw; } lv_display_t;
typedef struct lv_timer_t { void (*cb)(struct lv_timer_t *); void *user; bool paused; } lv_timer_t;
static lv_display_t *lv_display_create(uint32_t w, uint32_t h)
{
    if (mock_fail==3) return NULL;
    lv_display_t *display=calloc(1,sizeof(*display));
    ++mock_displays; display->w=w; display->h=h; display->rotation=LV_DISPLAY_ROTATION_0;
    return display;
}
static void lv_display_delete(lv_display_t *display) { --mock_displays; free(display); }
static void lv_display_set_color_format(lv_display_t *display, int cf) { display->bpp=cf==LV_COLOR_FORMAT_RGB565?2:3; }
static void lv_display_set_buffers(lv_display_t *display, void *a, void *b, size_t size, int mode)
{ (void)b; (void)size; (void)mode; display->pixels=a; display->draw.header.stride=display->w*display->bpp; }
static int lv_display_get_rotation(lv_display_t *display) { return display->rotation; }
static int32_t lv_display_get_horizontal_resolution(lv_display_t *display) { return display->w; }
static int32_t lv_display_get_vertical_resolution(lv_display_t *display) { return display->h; }
static lv_draw_buf_t *lv_display_get_buf_active(lv_display_t *display) { return &display->draw; }
static lv_obj_t *lv_display_get_screen_active(lv_display_t *display) { return display; }
static void lv_display_set_flush_cb(lv_display_t *display, void (*cb)(lv_display_t *,const lv_area_t *,uint8_t *)) { (void)display; (void)cb; }
static void lv_display_add_event_cb(lv_display_t *display, void (*cb)(lv_event_t *), int event, void *user)
{ (void)display; (void)cb; (void)event; (void)user; }
static bool lv_display_flush_is_last(lv_display_t *display) { (void)display; return true; }
static void lv_display_flush_ready(lv_display_t *display) { (void)display; ++mock_flush_ready; }
static void lv_obj_invalidate(lv_obj_t *object) { (void)object; ++mock_invalidations; }
static void lvgl_port_task_wake(int event, void *arg) { (void)event; (void)arg; }
static lv_timer_t *lv_timer_create(void (*cb)(lv_timer_t *), uint32_t period, void *user)
{
    (void)period;
    if (mock_fail==4) return NULL;
    lv_timer_t *timer=calloc(1,sizeof(*timer));
    ++mock_timers; timer->cb=cb; timer->user=user; return timer;
}
static void lv_timer_delete(lv_timer_t *timer) { --mock_timers; free(timer); }
static void *lv_timer_get_user_data(lv_timer_t *timer) { return timer->user; }
static void lv_timer_pause(lv_timer_t *timer) { timer->paused=true; }
static void lv_timer_resume(lv_timer_t *timer) { timer->paused=false; }
static void lv_timer_reset(lv_timer_t *timer) { (void)timer; }

typedef int i2c_port_t;
typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;
typedef struct {
    int i2c_port, sda_io_num, scl_io_num, clk_source, glitch_ignore_cnt;
    struct { bool enable_internal_pullup; } flags;
} i2c_master_bus_config_t;
typedef struct { int dev_addr_length, device_address; uint32_t scl_speed_hz; } i2c_device_config_t;
typedef struct { uint64_t pin_bit_mask; int mode, pull_up_en, pull_down_en, intr_type; } gpio_config_t;
#define BIT64(n) (UINT64_C(1)<<(n))
enum { I2C_ADDR_BIT_LEN_7, I2C_CLK_SRC_DEFAULT, I2C_NUM_0, GPIO_MODE_OUTPUT,
       GPIO_MODE_INPUT, GPIO_PULLUP_DISABLE, GPIO_PULLUP_ENABLE, GPIO_PULLDOWN_DISABLE,
       GPIO_INTR_DISABLE };
static int mock_ft_fail, mock_ft_objects, mock_ft_buses, mock_ft_devices, mock_ft_timeout;
static void *mock_ft_calloc(size_t count, size_t size)
{
    if (mock_ft_fail==1) return NULL;
    ++mock_ft_objects; return calloc(count,size);
}
static void mock_ft_free(void *object) { if (object) { --mock_ft_objects; free(object); } }
static esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *cfg, i2c_master_bus_handle_t *bus)
{
    (void)cfg;
    if (mock_ft_fail==2) return ESP_FAIL;
    ++mock_ft_buses; *bus=(void *)(uintptr_t)3; return ESP_OK;
}
static esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t bus) { (void)bus; --mock_ft_buses; return ESP_OK; }
static esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *cfg,
    i2c_master_dev_handle_t *device)
{
    (void)bus; (void)cfg;
    if (mock_ft_fail==3) return ESP_FAIL;
    ++mock_ft_devices; *device=(void *)(uintptr_t)4; return ESP_OK;
}
static esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t device) { (void)device; --mock_ft_devices; return ESP_OK; }
static esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint8_t address, int timeout)
{ (void)bus; (void)address; (void)timeout; return mock_ft_fail==4 ? ESP_FAIL : ESP_OK; }
static esp_err_t gpio_config(const gpio_config_t *cfg) { (void)cfg; return ESP_OK; }
static esp_err_t gpio_set_level(int pin, int level) { (void)pin; (void)level; return ESP_OK; }
static esp_err_t i2c_master_transmit(i2c_master_dev_handle_t device, const void *data, size_t bytes, int timeout)
{
    (void)device; (void)data; (void)bytes;
    mock_ft_timeout=timeout;
    return mock_ft_fail==6 ? ESP_FAIL : ESP_OK;
}
static esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t device, const void *request,
    size_t request_bytes, void *data, size_t bytes, int timeout)
{
    (void)device; (void)request_bytes;
    mock_ft_timeout=timeout;
    if (mock_ft_fail==5) return ESP_FAIL;
    memset(data,0,bytes);
    if (*(const uint8_t *)request==0xA3) ((uint8_t *)data)[0]=0x64;
    else if (*(const uint8_t *)request==0x02) ((uint8_t *)data)[0]=1;
    return ESP_OK;
}

/* ACTUAL_IMPLEMENTATION */

static void reset_mock(void)
{
    assert(!mock_clients && !mock_buffers && !mock_displays && !mock_timers);
    mock_ticks=0; mock_us=0; mock_fail=0; mock_scan=0; mock_requested=0;
    mock_writes=0; mock_flush_ready=0; mock_invalidations=0; mock_progress=true;
    mock_frame_cb=NULL;
    s_dpi_panel=NULL; s_ppa=NULL; s_retry_timer=NULL;
}

static void destroy_display(lv_display_t *display)
{
    mock_frame_cb=NULL;
    lv_timer_delete(s_retry_timer); s_retry_timer=NULL;
    heap_caps_free(display->pixels);
    lv_display_delete(display);
    ppa_unregister_client(s_ppa); s_ppa=NULL; s_dpi_panel=NULL;
}

int main(void)
{
    const lv_area_t full={0,0,63,31};
    for (int format=0; format<2; ++format)
    for (int rotation=0; rotation<4; ++rotation)
    for (int previous=0; previous<3; ++previous) {
        reset_mock(); mock_scan=previous; mock_requested=previous;
        int cf=format ? LV_COLOR_FORMAT_RGB888 : LV_COLOR_FORMAT_RGB565;
        lv_display_t *display=lcd_display_create(mock_panel,64,32,format ? 128 : 0,format ? 32 : 0,cf);
        assert(display && mock_requested==0 && !mock_writes);
        display->rotation=LV_DISPLAY_ROTATION_0+rotation;
        if (rotation&1) { display->w=32; display->h=64; }
        display->draw.header.stride=display->w*display->bpp;
        const lv_area_t area={0,0,display->w-1,display->h-1};
        lcd_display_flush_cb(display,&area,display->pixels);
        assert(mock_writes==1 && s_frame_done_count>=2 && mock_flush_ready==1);
        destroy_display(display);
    }
    reset_mock();
    mock_fb_capacity = 1728;
    assert(!lcd_display_create(mock_panel, 48, 12, 0, 0, LV_COLOR_FORMAT_RGB888));
    mock_fb_capacity = 1792;
    lv_display_t *padded = lcd_display_create(mock_panel, 48, 12, 0, 0, LV_COLOR_FORMAT_RGB888);
    assert(padded && s_fb_bytes == 1728 && s_ppa_fb_bytes == 1792);
    destroy_display(padded);
    mock_fb_capacity = sizeof(mock_fb[0]);

    for (int stage=1; stage<=6; ++stage) {
        reset_mock(); mock_fail=stage;
        assert(!lcd_display_create(mock_panel,64,32,0,0,LV_COLOR_FORMAT_RGB565));
        assert(!mock_clients && !mock_buffers && !mock_displays && !mock_timers && !mock_frame_cb);
    }
    reset_mock();
    lv_display_t *display=lcd_display_create(mock_panel,64,32,0,0,LV_COLOR_FORMAT_RGB565);
    assert(display);
    mock_progress=false;
    uint64_t start=mock_us;
    lcd_display_flush_cb(display,&full,display->pixels);
    assert(!mock_writes && mock_flush_ready==1 && mock_us-start<=260000);
    assert(s_fb_retiring[1] && !s_retry_timer->paused);
    mock_progress=true;
    s_retry_timer->cb(s_retry_timer);
    assert(mock_invalidations==1);
    lcd_display_flush_cb(display,&full,display->pixels);
    assert(mock_writes==1 && s_retry_timer->paused);
    mock_fail=7;
    lcd_display_flush_cb(display,&full,display->pixels);
    assert(s_force_full==2 && !s_retry_timer->paused);
    mock_fail=0;
    s_retry_timer->cb(s_retry_timer);
    lcd_display_flush_cb(display,&full,display->pixels);
    assert(mock_writes==2 && s_retry_timer->paused);
    destroy_display(display);

    lcd_touch_recovery_t recovery={0};
    mock_ticks=100000;
    assert(!lcd_touch_recovery_expired(&recovery));
    lcd_touch_recovery_mark_error(&recovery);
    mock_ticks+=299;
    assert(!lcd_touch_recovery_expired(&recovery));
    lcd_touch_recovery_mark_error(&recovery);
    ++mock_ticks;
    assert(lcd_touch_recovery_expired(&recovery));
    assert(!lcd_touch_recovery_expired(&recovery));
    lcd_touch_recovery_mark_error(&recovery);
    lcd_touch_recovery_mark_valid(&recovery);
    mock_ticks+=100000;
    assert(!lcd_touch_recovery_expired(&recovery));
    mock_ticks=UINT32_MAX-100;
    lcd_touch_recovery_mark_error(&recovery);
    mock_ticks=200;
    assert(lcd_touch_recovery_expired(&recovery));
    mock_command_count=0; mock_command_fail_at=0;
    assert(axs15260_send_init_cmds(mock_panel,0x77)==ESP_OK && mock_command_count==31);
    for (int command=1; command<=31; ++command) {
        mock_command_count=0; mock_command_fail_at=command;
        assert(axs15260_send_init_cmds(mock_panel,0x77)==ESP_FAIL);
        assert(mock_command_count==command);
    }
    const esp_touch_ft6336u_i2c_config_t i2c={.device_address=0x48};
    const esp_touch_ft6336u_config_t touch_cfg={.x_max=720,.y_max=720,.rst_gpio_num=-1,.int_gpio_num=-1};
    for (int stage=1; stage<=6; ++stage) {
        mock_ft_fail=stage;
        esp_touch_ft6336u_handle_t touch=(void *)(uintptr_t)5;
        assert(esp_touch_ft6336u_new(&i2c,&touch_cfg,&touch)!=ESP_OK && !touch);
        assert(!mock_ft_objects && !mock_ft_buses && !mock_ft_devices);
    }
    mock_ft_fail=0;
    esp_touch_ft6336u_handle_t touch=NULL;
    assert(esp_touch_ft6336u_new(&i2c,&touch_cfg,&touch)==ESP_OK && touch);
    assert(mock_ft_timeout<=20);
    touch->config.mirror_x=true; touch->config.mirror_y=true;
    assert(esp_touch_ft6336u_read_data(touch)==ESP_OK);
    esp_touch_point_t point;
    uint8_t points=0;
    assert(esp_touch_ft6336u_get_coordinates(touch,&point,1,&points));
    assert(points==1 && point.x==719 && point.y==719);
    mock_ft_fail=5;
    assert(esp_touch_ft6336u_read_data(touch)!=ESP_OK);
    assert(!esp_touch_ft6336u_get_coordinates(touch,&point,1,&points));
    assert(esp_touch_ft6336u_del(touch)==ESP_OK);
    assert(!mock_ft_objects && !mock_ft_buses && !mock_ft_devices);
    puts("通过：24 种显示交接、六处显示失败清理、同步恢复、PPA 重试、触摸异常释放、31 处 AXS 命令失败、六处 FT 初始化失败及超时/坐标边界");
    return 0;
}
