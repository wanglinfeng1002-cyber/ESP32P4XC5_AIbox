// -*- coding: utf-8 -*-
#include "sd_video_player.h"
#include "avi_mjpeg.h"
#include <dirent.h>
#include <strings.h>
#include <unistd.h>
#include "driver/sdmmc_host.h"
#include "driver/jpeg_decode.h"
#include "esp_cache.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"

#define MOUNT_POINT "/sdcard"
static const char *TAG="SD视频";
static volatile uint32_t s_refresh;
static StaticSemaphore_t s_sync_storage;
static SemaphoreHandle_t s_sync;

static bool IRAM_ATTR on_refresh(esp_lcd_panel_handle_t p, esp_lcd_dpi_panel_event_data_t *e, void *u)
{
    (void)p; (void)e; (void)u; ++s_refresh;
    BaseType_t woken=pdFALSE;
    xSemaphoreGiveFromISR(s_sync,&woken);
    return woken==pdTRUE;
}

static bool open_candidate(const char *path, const lcd_panel_desc_t *pd, FILE **file, avi_mjpeg_t *avi)
{
    FILE *f=fopen(path,"rb");
    if (!f) return false;
    // AVI 索引已提供每帧位置。关闭 stdio 预读，避免下一帧 fseek 倒退并让 FatFs 重走簇链。
    if (setvbuf(f,NULL,_IONBF,0)) { fclose(f);return false; }
    if (!avi_mjpeg_open(f,avi)) { fclose(f); return false; }
    if (avi->width!=pd->h_res || avi->height!=pd->v_res) {
        free(avi->frames); memset(avi,0,sizeof(*avi)); fclose(f); return false;
    }
    *file=f;
    ESP_LOGI(TAG,"找到 MJPEG 视频：%s，%lux%lu，%lu 帧，%.2f FPS",path,
        (unsigned long)avi->width,(unsigned long)avi->height,(unsigned long)avi->count,(double)avi->rate/avi->scale);
    return true;
}

static bool find_video(const lcd_panel_desc_t *pd, FILE **file, avi_mjpeg_t *avi)
{
    char path[384];
    snprintf(path,sizeof(path),MOUNT_POINT "/videos/ysjf_%lux%lu_30fps.avi",
        (unsigned long)pd->h_res,(unsigned long)pd->v_res);
    if (open_candidate(path,pd,file,avi)) return true;
    snprintf(path,sizeof(path),MOUNT_POINT "/videos/anime_%lux%lu_30fps.avi",
        (unsigned long)pd->h_res,(unsigned long)pd->v_res);
    if (open_candidate(path,pd,file,avi)) return true;
    snprintf(path,sizeof(path),MOUNT_POINT "/videos/testsrc2_%lux%lu_30fps_10s.avi",
        (unsigned long)pd->h_res,(unsigned long)pd->v_res);
    if (open_candidate(path,pd,file,avi)) return true;
    DIR *d=opendir(MOUNT_POINT "/videos");
    if (!d) return false;
    bool found=false;
    struct dirent *entry;
    while ((entry=readdir(d))) {
        size_t n=strlen(entry->d_name);
        if (entry->d_name[0]=='.' || n<5 || strcasecmp(entry->d_name+n-4,".avi")) continue;
        int len=snprintf(path,sizeof(path),MOUNT_POINT "/videos/%s",entry->d_name);
        if (len>0 && len<sizeof(path) && open_candidate(path,pd,file,avi)) { found=true; break; }
    }
    closedir(d); return found;
}

esp_err_t sd_video_play_if_available(const lcd_panel_desc_t *pd, esp_lcd_panel_handle_t panel)
{
    sdmmc_card_t *card=NULL;
    sd_pwr_ctrl_handle_t power=NULL;
    FILE *file=NULL;
    avi_mjpeg_t avi={0};
    jpeg_decoder_handle_t decoder=NULL;
    uint8_t *packet=NULL, *pixels=NULL;
    size_t packet_capacity=0,pixel_capacity=0;
    bool callbacks=false;
    esp_err_t ret;
    sd_pwr_ctrl_ldo_config_t ldo={.ldo_chan_id=4};
    ret=sd_pwr_ctrl_new_on_chip_ldo(&ldo,&power);
    if (ret!=ESP_OK) return ret;
    sdmmc_host_t host=SDMMC_HOST_DEFAULT();
    host.slot=SDMMC_HOST_SLOT_0; host.max_freq_khz=SDMMC_FREQ_HIGHSPEED; host.pwr_ctrl_handle=power;
    sdmmc_slot_config_t slot=SDMMC_SLOT_CONFIG_DEFAULT();
    // 本板 SD 卡接口：CLK43/CMD44/D0..D3=39..42，片内 LDO4 供电。
    slot.clk=GPIO_NUM_43; slot.cmd=GPIO_NUM_44; slot.d0=GPIO_NUM_39;
    slot.d1=GPIO_NUM_40; slot.d2=GPIO_NUM_41; slot.d3=GPIO_NUM_42;
    slot.width=4; slot.flags|=SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    esp_vfs_fat_sdmmc_mount_config_t mount={.format_if_mount_failed=false,.max_files=4,.allocation_unit_size=16384};
    for (unsigned attempt=0;attempt<3;++attempt) {
        ret=esp_vfs_fat_sdmmc_mount(MOUNT_POINT,&host,&slot,&mount,&card);
        if (ret==ESP_OK || ret!=ESP_ERR_TIMEOUT) break;
        // 热插卡后的时钟同步可能暂时超时；有限重试，避免一次超时就跳过视频。
        ESP_LOGW(TAG,"SD 卡初始化超时，第 %u 次尝试：%s",attempt+1,esp_err_to_name(ret));
        if (attempt<2) vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (ret!=ESP_OK) {
        ESP_LOGI(TAG,"未能挂载 SD 卡，继续 LVGL：%s",esp_err_to_name(ret));
        ret=ESP_ERR_NOT_FOUND; goto done;
    }
    if (!find_video(pd,&file,&avi)) { ret=ESP_ERR_NOT_FOUND; goto done; }
    const unsigned bpp=pd->color_format==LV_COLOR_FORMAT_RGB565?2:3;
    // IDF JPEG 硬件按 MCU 块补齐到 16 像素；复制可见区须使用补齐后的跨度。
    const unsigned raw_w=(avi.width+15)&~15U, raw_h=(avi.height+15)&~15U;
    const unsigned stride=pd->dpi_h_res?pd->dpi_h_res:pd->h_res;
    const size_t fb_bytes=(size_t)stride*pd->v_res*bpp;
    if (pd->dpi_x_offset+pd->h_res>stride) { ret=ESP_ERR_INVALID_SIZE; goto done; }
    jpeg_decode_memory_alloc_cfg_t in_mem={.buffer_direction=JPEG_DEC_ALLOC_INPUT_BUFFER};
    jpeg_decode_memory_alloc_cfg_t out_mem={.buffer_direction=JPEG_DEC_ALLOC_OUTPUT_BUFFER};
    packet=jpeg_alloc_decoder_mem(avi.largest+64,&in_mem,&packet_capacity);
    pixels=jpeg_alloc_decoder_mem((size_t)raw_w*raw_h*bpp,&out_mem,&pixel_capacity);
    if (!packet || !pixels) { ret=ESP_ERR_NO_MEM; goto done; }
    jpeg_decode_engine_cfg_t engine={.timeout_ms=1000};
    ret=jpeg_new_decoder_engine(&engine,&decoder);
    if (ret!=ESP_OK) goto done;
    jpeg_decode_cfg_t config={.output_format=bpp==2?JPEG_DECODE_OUT_FORMAT_RGB565:JPEG_DECODE_OUT_FORMAT_RGB888,
        .rgb_order=JPEG_DEC_RGB_ELEMENT_ORDER_BGR,.conv_std=JPEG_YUV_RGB_CONV_STD_BT601};
    void *fb[3]={0};
    unsigned buffers=3;
    ret=esp_lcd_dpi_panel_get_frame_buffer(panel,3,&fb[0],&fb[1],&fb[2]);
    if (ret!=ESP_OK) {
        buffers=2;
        ret=esp_lcd_dpi_panel_get_frame_buffer(panel,2,&fb[0],&fb[1]);
    }
    if (ret!=ESP_OK) goto done;
    if (!s_sync) s_sync=xSemaphoreCreateBinaryStatic(&s_sync_storage);
    s_refresh=0;
    esp_lcd_dpi_panel_event_callbacks_t cbs={.on_frame_buf_complete=on_refresh};
    ret=esp_lcd_dpi_panel_register_event_callbacks(panel,&cbs,NULL);
    if (ret!=ESP_OK) goto done;
    callbacks=true;
    bool retiring[3]={false,false,false};
    bool cleared[3]={false,false,false};
    uint32_t retired_at[3]={0};
    unsigned active=0;
    uint32_t loop=0;
    for (;;) {
        const int64_t started=esp_timer_get_time();
        unsigned displayed=0;
        for (unsigned n=0;n<avi.count;++n) {
            avi_frame_t frame=avi.frames[n];
            // 新版 newlib 的无缓冲 fread 会逐字节调用读接口；帧数据必须走 POSIX 批量读取。
            int fd=fileno(file);
            if (lseek(fd,frame.offset,SEEK_SET)!=(off_t)frame.offset) { ret=ESP_FAIL;goto done; }
            size_t received=0;
            while (received<frame.bytes) {
                ssize_t got=read(fd,packet+received,frame.bytes-received);
                if (got<=0) { ret=ESP_FAIL;goto done; }
                received+=(size_t)got;
            }
            jpeg_decode_picture_info_t info;
            ret=jpeg_decoder_get_info(packet,frame.bytes,&info);
            if (ret!=ESP_OK || info.width!=avi.width || info.height!=avi.height) { ret=ESP_ERR_INVALID_SIZE; goto done; }
            uint32_t bytes=0;
            ret=jpeg_decoder_process(decoder,&config,packet,frame.bytes,pixels,pixel_capacity,&bytes);
            if (ret!=ESP_OK || bytes<(size_t)raw_w*raw_h*bpp) { if(ret==ESP_OK)ret=ESP_ERR_INVALID_SIZE; goto done; }
            unsigned target=(active+1)%buffers;
            int64_t wait_started=esp_timer_get_time();
            // 与显示层一致，退出扫描后等待两个刷新周期，再修改旧帧缓冲。
            while (retiring[target] && (uint32_t)(s_refresh-retired_at[target])<2) {
                if (esp_timer_get_time()-wait_started>1000000) { ret=ESP_ERR_TIMEOUT; goto done; }
                xSemaphoreTake(s_sync,pdMS_TO_TICKS(10));
            }
            // 可见区每帧完整覆盖；未接出的列只需首次清零，避免每帧重复写入整块 PSRAM。
            if (!cleared[target]) { memset(fb[target],0,fb_bytes);cleared[target]=true; }
            for (unsigned y=0;y<avi.height;++y) memcpy((uint8_t *)fb[target]+((size_t)y*stride+pd->dpi_x_offset)*bpp,
                pixels+(size_t)y*raw_w*bpp,(size_t)avi.width*bpp);
            int64_t due=started+(int64_t)n*avi.scale*1000000/avi.rate;
            while (esp_timer_get_time()<due) vTaskDelay(1);
            ret=esp_cache_msync(fb[target],fb_bytes,ESP_CACHE_MSYNC_FLAG_DIR_C2M|ESP_CACHE_MSYNC_FLAG_UNALIGNED);
            if (ret!=ESP_OK) goto done;
            ret=esp_lcd_panel_draw_bitmap(panel,0,0,stride,pd->v_res,fb[target]);
            if (ret!=ESP_OK) goto done;
            retired_at[active]=s_refresh; retiring[active]=true; retiring[target]=false; active=target;
            if (!loop && !n) ESP_LOGI(TAG,"进入 MJPEG 硬件解码视频模式，跳过 LVGL；可见=%lux%lu，DPI=%u 列，偏移=%lu",
                (unsigned long)avi.width,(unsigned long)avi.height,stride,(unsigned long)pd->dpi_x_offset);
            ++displayed; vTaskDelay(1);
        }
        int64_t end=started+(int64_t)avi.count*avi.scale*1000000/avi.rate;
        while (esp_timer_get_time()<end) vTaskDelay(1);
        int64_t elapsed=esp_timer_get_time()-started;
        ESP_LOGI(TAG,"MJPEG 视频循环 #%lu：显示=%u 帧，耗时=%.2f 秒，实际=%.2f FPS",
            (unsigned long)++loop,displayed,elapsed/1000000.0,displayed*1000000.0/(elapsed?elapsed:1));
    }
done:
    if (callbacks) { esp_lcd_dpi_panel_event_callbacks_t empty={0}; esp_lcd_dpi_panel_register_event_callbacks(panel,&empty,NULL); }
    if (decoder) jpeg_del_decoder_engine(decoder);
    free(packet); free(pixels); free(avi.frames);
    if (file) fclose(file);
    if (card) esp_vfs_fat_sdcard_unmount(MOUNT_POINT,card);
    if (power) sd_pwr_ctrl_del_on_chip_ldo(power);
    return ret;
}
