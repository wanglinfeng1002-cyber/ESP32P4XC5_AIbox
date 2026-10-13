// -*- coding: utf-8 -*-
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"
#include "driver/sdmmc_host.h"
#include "driver/usb_serial_jtag.h"
#include "sdmmc_cmd.h"
#include "diskio_impl.h"
#include "diskio_sdmmc.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "esp_log.h"
#include "psa/crypto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG="SD存储桥";
static tinyusb_msc_storage_handle_t storage;
static sdmmc_card_t card;
static DSTATUS bridge_disk_status(BYTE drive) { (void)drive;return 0; }
static DRESULT bridge_disk_read(BYTE drive,BYTE *data,DWORD sector,UINT count)
{ (void)drive;return sdmmc_read_sectors(&card,data,sector,count)==ESP_OK?RES_OK:RES_ERROR; }
static DRESULT bridge_disk_write(BYTE drive,const BYTE *data,DWORD sector,UINT count)
{
    (void)drive;
    // 本卡在连续 CMD25 写入时超时并停留在接收状态；改用公开 SDMMC API 的单块 CMD24。
    for(UINT n=0;n<count;++n) {
        esp_err_t ret=sdmmc_write_sectors(&card,data+(size_t)n*card.csd.sector_size,sector+n,1);
        if(ret!=ESP_OK) { ESP_LOGE(TAG,"SD 卡单块写入失败：扇区=%lu，原因=%s",(unsigned long)(sector+n),esp_err_to_name(ret));return RES_ERROR; }
    }
    return RES_OK;
}
static DRESULT bridge_disk_ioctl(BYTE drive,BYTE command,void *data)
{
    (void)drive;
    if(command==CTRL_SYNC)return RES_OK;
    if(command==GET_SECTOR_COUNT){*(DWORD *)data=card.csd.capacity;return RES_OK;}
    if(command==GET_SECTOR_SIZE){*(WORD *)data=card.csd.sector_size;return RES_OK;}
    if(command==GET_BLOCK_SIZE){*(DWORD *)data=1;return RES_OK;}
    return RES_PARERR;
}
static const ff_diskio_impl_t single_block_disk={.init=bridge_disk_status,.status=bridge_disk_status,.read=bridge_disk_read,.write=bridge_disk_write,.ioctl=bridge_disk_ioctl};
static const tusb_desc_device_t device={
    .bLength=sizeof(tusb_desc_device_t),.bDescriptorType=TUSB_DESC_DEVICE,.bcdUSB=0x0200,
    .bMaxPacketSize0=64,.idVendor=0x303A,.idProduct=0x4002,.bcdDevice=0x0100,
    .iManufacturer=1,.iProduct=2,.iSerialNumber=3,.bNumConfigurations=1
};
static const uint8_t fs_desc[]={TUD_CONFIG_DESCRIPTOR(1,1,0,TUD_CONFIG_DESC_LEN+TUD_MSC_DESC_LEN,0,100),TUD_MSC_DESCRIPTOR(0,0,0x01,0x81,64)};
#if TUD_OPT_HIGH_SPEED
static const uint8_t hs_desc[]={TUD_CONFIG_DESCRIPTOR(1,1,0,TUD_CONFIG_DESC_LEN+TUD_MSC_DESC_LEN,0,100),TUD_MSC_DESCRIPTOR(0,0,0x01,0x81,512)};
static const tusb_desc_device_qualifier_t qualifier={.bLength=sizeof(tusb_desc_device_qualifier_t),.bDescriptorType=TUSB_DESC_DEVICE_QUALIFIER,.bcdUSB=0x0200,.bMaxPacketSize0=64,.bNumConfigurations=1};
#endif
static const char *strings[]={ (const char[]){9,4},"ESP32-P4","SD卡存储桥","80F1B2D7B7ED" };

static void reply(const char *text)
{ usb_serial_jtag_write_bytes(text,strlen(text),pdMS_TO_TICKS(3000)); usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(3000)); }

static bool read_exact(void *data,size_t bytes)
{
    uint8_t *p=data;
    while(bytes) {
        int got=usb_serial_jtag_read_bytes(p,bytes,pdMS_TO_TICKS(10000));
        if(got<=0)return false;
        p+=got; bytes-=got;
    }
    return true;
}

static void upload(const char *command)
{
    char name[96],expected[65]; unsigned long size;
    if(sscanf(command,"PUT %95s %lu %64s",name,&size,expected)!=3 || !size || size>512*1024*1024UL || strlen(expected)!=64 ||
        strspn(name,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.")!=strlen(name) || name[0]=='.') { reply("ERROR 参数无效\n"); return; }
    // Windows 未枚举 MSC 盘时，改用独立 USB-JTAG 通道传输；先解除 MSC 对介质的所有权。
    if(tinyusb_msc_set_storage_mount_point(storage,TINYUSB_MSC_STORAGE_MOUNT_APP)!=ESP_OK) { reply("ERROR SD挂载失败\n"); return; }
    BYTE drive=ff_diskio_get_pdrv_card(&card);
    if(drive==FF_DRV_NOT_USED){reply("ERROR SD磁盘映射失败\n");return;}
    ff_diskio_register(drive,&single_block_disk);
    mkdir("/sdcard/videos",0777);
    char path[160],temporary[170],backup[170];
    snprintf(path,sizeof(path),"/sdcard/videos/%s",name);
    snprintf(temporary,sizeof(temporary),"%s.part",path);
    snprintf(backup,sizeof(backup),"%s.bak",path);
    FILE *f=fopen(temporary,"wb");
    uint8_t *buffer=malloc(16384);
    if(!f || !buffer) { if(f)fclose(f); free(buffer); reply("ERROR 文件创建失败\n"); return; }
    esp_log_level_set("*",ESP_LOG_NONE);
    esp_log_level_set("diskio_sdmmc",ESP_LOG_ERROR);
    esp_log_level_set("sdmmc_cmd",ESP_LOG_ERROR);
    esp_log_level_set("sdmmc_req",ESP_LOG_ERROR);
    esp_log_level_set("SD_TRANS",ESP_LOG_ERROR);
    esp_log_level_set("SD_HOST",ESP_LOG_ERROR);
    esp_log_level_set(TAG,ESP_LOG_ERROR);
    reply("READY\n");
    psa_hash_operation_t sha=PSA_HASH_OPERATION_INIT;
    if(psa_hash_setup(&sha,PSA_ALG_SHA_256)!=PSA_SUCCESS) { fclose(f); free(buffer); reply("ERROR 哈希初始化失败\n"); return; }
    bool success=true;
    char failure[128]="ERROR 传输或哈希校验失败\n";
    for(unsigned long done=0;done<size;) {
        size_t block=size-done>4096?4096:size-done;
        if(!read_exact(buffer,block)) { snprintf(failure,sizeof(failure),"ERROR USB读取超时，已收到=%lu\n",done);success=false;break; }
        size_t written=fwrite(buffer,1,block,f);
        if(written!=block) { snprintf(failure,sizeof(failure),"ERROR SD写入失败，偏移=%lu，写入=%u，errno=%d\n",done,(unsigned)written,errno);success=false;break; }
        psa_status_t hash_ret=psa_hash_update(&sha,buffer,block);
        if(hash_ret!=PSA_SUCCESS) { snprintf(failure,sizeof(failure),"ERROR 哈希更新失败，偏移=%lu，状态=%ld\n",done,(long)hash_ret);success=false;break; }
        done+=block; reply("ACK\n");
    }
    uint8_t digest[32]={0}; char hex[65];
    size_t digest_size=0;
    if(psa_hash_finish(&sha,digest,sizeof(digest),&digest_size)!=PSA_SUCCESS || digest_size!=32)success=false;
    psa_hash_abort(&sha);
    for(unsigned i=0;i<32;++i)snprintf(hex+2*i,3,"%02x",digest[i]);
    if(fflush(f) || fsync(fileno(f)))success=false;
    if(fclose(f))success=false;
    if(strcmp(hex,expected))success=false;
    // 同时核对实际落盘内容，不能把接收缓冲区的摘要当成 SD 卡读回校验。
    if(success) {
        FILE *verify=fopen(temporary,"rb");
        psa_hash_operation_t check=PSA_HASH_OPERATION_INIT;
        size_t checked=0;
        if(!verify || psa_hash_setup(&check,PSA_ALG_SHA_256)!=PSA_SUCCESS)success=false;
        if(success) {
            size_t got;
            while((got=fread(buffer,1,16384,verify))) {
                checked+=got;
                if(psa_hash_update(&check,buffer,got)!=PSA_SUCCESS){success=false;break;}
            }
            if(ferror(verify) || checked!=size)success=false;
            uint8_t disk_digest[32];size_t disk_size=0;
            if(psa_hash_finish(&check,disk_digest,sizeof(disk_digest),&disk_size)!=PSA_SUCCESS ||
                disk_size!=32 || memcmp(disk_digest,digest,32))success=false;
        }
        psa_hash_abort(&check);
        if(verify)fclose(verify);
    }
    free(buffer);
    bool had_old=false;
    if(success) {
        struct stat st;
        had_old=stat(path,&st)==0;
        if(had_old) { unlink(backup); if(rename(path,backup))success=false; }
        if(success && rename(temporary,path)) {
            success=false;
            if(had_old)rename(backup,path);
        }
        if(success && had_old)unlink(backup);
    }
    if(!success)unlink(temporary);
    if(success) { char ack[96]; snprintf(ack,sizeof(ack),"DONE %s\n",hex); reply(ack); }
    else reply(failure);
    esp_log_level_set("*",ESP_LOG_INFO);
}

static void delete_video(const char *name)
{
    if(!name[0] || strlen(name)>95 || name[0]=='.' ||
        strspn(name,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.")!=strlen(name)) {
        reply("ERROR 删除文件名无效\n");return;
    }
    if(tinyusb_msc_set_storage_mount_point(storage,TINYUSB_MSC_STORAGE_MOUNT_APP)!=ESP_OK) {
        reply("ERROR SD挂载失败\n");return;
    }
    BYTE drive=ff_diskio_get_pdrv_card(&card);
    if(drive==FF_DRV_NOT_USED){reply("ERROR SD磁盘映射失败\n");return;}
    ff_diskio_register(drive,&single_block_disk);
    char path[160],response[128];
    snprintf(path,sizeof(path),"/sdcard/videos/%s",name);
    // 删除限定在 videos 根目录；客户端仅在所有新素材读回校验成功后发送。
    if(unlink(path) && errno!=ENOENT){reply("ERROR 旧文件删除失败\n");return;}
    snprintf(response,sizeof(response),"DELETED %s\n",name);reply(response);
}

void app_main(void)
{
    usb_serial_jtag_driver_config_t serial_cfg={.rx_buffer_size=65536,.tx_buffer_size=8192};
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&serial_cfg));
    ESP_ERROR_CHECK(psa_crypto_init()==PSA_SUCCESS?ESP_OK:ESP_FAIL);
    sd_pwr_ctrl_ldo_config_t ldo={.ldo_chan_id=4}; sd_pwr_ctrl_handle_t power;
    ESP_ERROR_CHECK(sd_pwr_ctrl_new_on_chip_ldo(&ldo,&power));
    sdmmc_host_t host=SDMMC_HOST_DEFAULT(); host.slot=SDMMC_HOST_SLOT_0; host.pwr_ctrl_handle=power;
    // 临时写卡优先采用保守时钟，减少连续写入时的板级信号裕量问题。
    host.max_freq_khz=10000;
    sdmmc_slot_config_t slot=SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk=43;slot.cmd=44;slot.d0=39;slot.d1=40;slot.d2=41;slot.d3=42;slot.width=4;slot.flags|=SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    ESP_ERROR_CHECK(host.init()); ESP_ERROR_CHECK(sdmmc_host_init_slot(host.slot,&slot));
    esp_err_t ret=ESP_FAIL;
    for(unsigned n=0;n<3;++n) { ret=sdmmc_card_init(&host,&card); if(ret==ESP_OK)break; vTaskDelay(pdMS_TO_TICKS(300)); }
    ESP_ERROR_CHECK(ret);
    tinyusb_msc_storage_config_t cfg={.mount_point=TINYUSB_MSC_STORAGE_MOUNT_USB,.medium.card=&card,
        .fat_fs={.base_path="/sdcard",.config={.format_if_mount_failed=false,.max_files=4},.do_not_format=true,.format_flags=0}};
    ESP_ERROR_CHECK(tinyusb_msc_new_storage_sdmmc(&cfg,&storage));
    tinyusb_config_t usb=TINYUSB_DEFAULT_CONFIG();
    usb.descriptor.device=&device;usb.descriptor.full_speed_config=fs_desc;
    usb.descriptor.string=strings;usb.descriptor.string_count=4;
#if TUD_OPT_HIGH_SPEED
    usb.descriptor.high_speed_config=hs_desc;usb.descriptor.qualifier=&qualifier;
#endif
    ESP_ERROR_CHECK(tinyusb_driver_install(&usb));
    ESP_LOGI(TAG,"SD 卡 USB 存储就绪；现有文件系统保持原样，支持 USB-JTAG 自动上传");
    char line[256]; size_t used=0;
    for(;;) {
        char c;
        if(usb_serial_jtag_read_bytes(&c,1,pdMS_TO_TICKS(100))!=1)continue;
        if(c=='\n') {
            line[used]=0;used=0;
            if(!strcmp(line,"PING"))reply("BRIDGE_READY\n");
            else if(!strncmp(line,"PUT ",4))upload(line);
            else if(!strncmp(line,"DELETE ",7))delete_video(line+7);
            else if(!strcmp(line,"EXPOSE")) { ret=tinyusb_msc_set_storage_mount_point(storage,TINYUSB_MSC_STORAGE_MOUNT_USB); reply(ret==ESP_OK?"EXPOSED\n":"ERROR USB切换失败\n"); }
        } else if(c!='\r') { if(used<sizeof(line)-1)line[used++]=c;else used=0; }
    }
}
