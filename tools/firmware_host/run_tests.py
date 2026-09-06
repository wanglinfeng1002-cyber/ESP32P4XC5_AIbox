"""编译生产存储和接收代码，验证中断、槽状态、语义与 CRC 恢复。"""
from pathlib import Path
import ctypes
import json
import subprocess
import sys
ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / 'build/pet_firmware_tests'
OUT.mkdir(parents=True, exist_ok=True)
INC = OUT / 'include'
INC.mkdir(exist_ok=True)
headers = {
'stdatomic.h': '#pragma once\n#include <stdbool.h>\ntypedef unsigned atomic_uint;\ntypedef bool atomic_bool;\n#define atomic_load(p) (*(p))\n',
'esp_err.h': '#pragma once\ntypedef int esp_err_t;\n#define ESP_OK 0\n#define ESP_ERR_NOT_FOUND 1\n#define ESP_ERR_INVALID_STATE 2\n#define ESP_ERR_INVALID_ARG 3\n#define ESP_ERR_NO_MEM 4\n#define ESP_ERR_INVALID_CRC 5\n',
'esp_rom_crc.h': '#pragma once\n#include <stdint.h>\nuint32_t esp_rom_crc32_le(uint32_t,const uint8_t *,uint32_t);\n',
'esp_log.h': '#pragma once\n#define ESP_LOGI(...)\n#define ESP_LOGW(...)\n#define ESP_LOGE(...)\n',
'stdlib.h': '#pragma once\n#include <stddef.h>\nvoid *malloc(size_t);\nvoid free(void *);\n',
'stdio.h': '#pragma once\nint sscanf(const char *,const char *,...);\n',
'string.h': '#pragma once\n#include <stddef.h>\nvoid *memcpy(void *,const void *,size_t);\nvoid *memset(void *,int,size_t);\nint memcmp(const void *,const void *,size_t);\nint strcmp(const char *,const char *);\nsize_t strlen(const char *);\n',
'freertos/FreeRTOS.h': '#pragma once\n#include <stdint.h>\n',
'freertos/task.h': '#pragma once\nvoid vTaskDelay(unsigned);\n',
'esp_partition.h': '''#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct { size_t size; } esp_partition_t;
typedef unsigned esp_partition_mmap_handle_t;
#define ESP_PARTITION_TYPE_DATA 1
#define ESP_PARTITION_MMAP_DATA 0
const esp_partition_t *esp_partition_find_first(int,int,const char *);
esp_err_t esp_partition_read(const esp_partition_t *,size_t,void *,size_t);
esp_err_t esp_partition_write(const esp_partition_t *,size_t,const void *,size_t);
esp_err_t esp_partition_erase_range(const esp_partition_t *,size_t,size_t);
esp_err_t esp_partition_mmap(const esp_partition_t *,size_t,size_t,int,const void **,esp_partition_mmap_handle_t *);
void esp_partition_munmap(esp_partition_mmap_handle_t);
''',
}
for name, content in headers.items():
    p = INC / name
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(content, encoding='utf-8')
storage = ROOT / 'components/codex_pet/src/codex_pet_storage.c'
link = (ROOT / 'main/codex_link.c').read_text(encoding='utf-8')
start = link.index('typedef struct {\n    char line[LINE_BUF_SIZE];')
end = link.index('static void drain_cdc_rx', start)
rx = link[start:end]
reset_start = link.index('static void reset_rx_session(')
reset_end = link.index('static void rx_task(', reset_start)
reset = link[reset_start:reset_end]
tx_start = link.index('static void drain_tx_queue(')
tx_end = link.index('/* 百分比协议', tx_start)
tx = link[tx_start:tx_end]
code = r'''
#include <stdarg.h>
#include <stdatomic.h>
#include "STORAGE_SOURCE"
uint32_t esp_rom_crc32_le(uint32_t crc,const uint8_t *p,uint32_t n){crc=~crc;while(n--){crc^=*p++;for(int i=0;i<8;++i)crc=(crc>>1)^(0xEDB88320u&-(int)(crc&1));}return ~crc;}
static unsigned char flash_data[0x3F0000];
static unsigned char heap_data[0x100000];
static size_t heap_used;
static esp_partition_t part = {sizeof(flash_data)};
void *malloc(size_t n) { n=(n+15)&~(size_t)15; if(heap_used+n>sizeof(heap_data))return 0; void *p=heap_data+heap_used;heap_used+=n;return p; }
void free(void *p) { (void)p; }
size_t strlen(const char *s) {size_t n=0;while(s[n])++n;return n;}
int strcmp(const char *a,const char *b) {while(*a && *a==*b){++a;++b;}return (unsigned char)*a-(unsigned char)*b;}
int sscanf(const char *s,const char *fmt,...) { (void)fmt;va_list a;va_start(a,fmt);unsigned *v=va_arg(a,unsigned *);*v=0;va_end(a);return s[0]=='0'&&s[1]=='0';}
void vTaskDelay(unsigned n) {(void)n;}
const esp_partition_t *esp_partition_find_first(int a,int b,const char *c){(void)a;(void)b;(void)c;return &part;}
esp_err_t esp_partition_read(const esp_partition_t *p,size_t o,void *b,size_t n){if(o>p->size||n>p->size-o)return 3;memcpy(b,flash_data+o,n);return 0;}
esp_err_t esp_partition_write(const esp_partition_t *p,size_t o,const void *b,size_t n){if(o>p->size||n>p->size-o)return 3;memcpy(flash_data+o,b,n);return 0;}
esp_err_t esp_partition_erase_range(const esp_partition_t *p,size_t o,size_t n){if(o>p->size||n>p->size-o)return 3;memset(flash_data+o,255,n);return 0;}
esp_err_t esp_partition_mmap(const esp_partition_t *p,size_t o,size_t n,int a,const void **b,esp_partition_mmap_handle_t *h){(void)a;if(o>p->size||n>p->size-o)return 3;*b=flash_data+o;*h=1;return 0;}
void esp_partition_munmap(esp_partition_mmap_handle_t h){(void)h;}
static const char sha[]="0000000000000000000000000000000000000000000000000000000000000000";
static void reset_fixture(void){memset(flash_data,255,sizeof(flash_data));memset(s_slots,0,sizeof(s_slots));memset(&s_transfer,0,sizeof(s_transfer));s_partition=0;s_initialized=false;s_active_slot=-1;s_active_map=0;s_active_data=0;heap_used=0;}
static void install_package(size_t o,const char *id,unsigned gen){
    codex_pet_package_header_t h={0};
    memcpy(h.magic,"CPET",4);h.version=2;h.header_size=256;h.generation=gen;h.width=1;h.height=1;h.frame_count=1;h.anim_entry_count=1;h.state_count=9;h.pixel_format=2;
    h.state_table_offset=256;h.frame_table_offset=292;h.pixel_data_offset=296;h.pixel_data_size=1025;h.total_size=1321;
    memcpy(h.avatar_id,id,strlen(id)+1);memset(flash_data+o+256,0,1065);
    for(unsigned i=0;i<9;++i){codex_pet_package_state_t st={0,1};memcpy(flash_data+o+256+i*4,&st,4);}
    codex_pet_package_frame_t frame={0,100};memcpy(flash_data+o+292,&frame,4);
    h.payload_crc32=crc32_bytes(flash_data+o+256,1065);h.header_crc32=crc32_bytes((const uint8_t *)&h,256);memcpy(flash_data+o,&h,256);
}
int probe_stale_slot(void){reset_fixture();install_package(0,"oldA",2);install_package(0x1F0000,"oldB",1);if(codex_pet_storage_init())return -1;codex_pet_storage_release_mapping();if(codex_pet_storage_begin(1321,"newC",sha))return -2;codex_pet_storage_abort();codex_pet_storage_status_t st;codex_pet_storage_get_status(&st);slot_info_t check;return st.slots[1].available || scan_slot(1,&check) || !scan_slot(0,&check);}
#define LINE_BUF_SIZE 32768
static unsigned s_rx_epoch;
static atomic_uint s_session_epoch;
static int64_t s_last_rx_us;
typedef struct {char line[1024];size_t len;} tx_item_t;
static tx_item_t s_pending_tx;
static size_t s_pending_tx_offset;
static void *s_tx_queue;
static atomic_bool s_host_online;
static void xQueueReset(void *p){(void)p;}
static void tud_cdc_n_read_flush(int i){(void)i;}
static void tud_cdc_n_write_clear(int i){(void)i;}
static int64_t esp_timer_get_time(void){return 100;}
static int handled;
static void handle_line(const char *s){(void)s;++handled;codex_pet_storage_abort();}
static void send_avatar_reply(const char *a,bool b,esp_err_t c){(void)a;(void)b;(void)c;}
RX_SOURCE
RESET_SOURCE
int probe_binary_abort(void){reset_fixture();handled=0;s_binary_discard_remaining=0;memset(&s_rx_line_state,0,sizeof(s_rx_line_state));if(codex_pet_storage_begin(1321,"newC",sha))return -1;const char *cmd="{\"type\":\"avatar_abort\"}\n";process_rx_bytes(&s_rx_line_state,(const uint8_t *)cmd,strlen(cmd));if(handled||!codex_pet_storage_is_receiving())return 1;s_binary_discard_remaining=999;reset_rx_session("测试断线");if(codex_pet_storage_is_receiving()||s_binary_discard_remaining)return 2;process_rx_bytes(&s_rx_line_state,(const uint8_t *)cmd,strlen(cmd));return handled!=1;}
int probe_invalid_semantics_commit(void){reset_fixture();codex_pet_storage_init();install_package(0x1F0000,"bad",1);unsigned char packet[1321];memcpy(packet,flash_data+0x1F0000,sizeof(packet));codex_pet_package_header_t *h=(void *)packet;packet[292]=2;h->payload_crc32=crc32_bytes(packet+256,sizeof(packet)-256);h->header_crc32=0;h->header_crc32=crc32_bytes(packet,256);if(codex_pet_storage_begin(sizeof(packet),"bad",sha))return -1;if(codex_pet_storage_write(packet,sizeof(packet)))return -2;return codex_pet_storage_commit()!=ESP_ERR_INVALID_CRC;}
int probe_valid_commit(void){reset_fixture();codex_pet_storage_init();install_package(0x1F0000,"good",1);unsigned char packet[1321];memcpy(packet,flash_data+0x1F0000,sizeof(packet));if(codex_pet_storage_begin(sizeof(packet),"good",sha))return 1;for(unsigned i=0;i<sizeof(packet);++i)if(codex_pet_storage_write(packet+i,1))return 2;if(codex_pet_storage_commit())return 3;codex_pet_storage_release_mapping();slot_info_t chk;return !scan_slot(0,&chk);}
int probe_crc_golden(void){const uint8_t *p=(const uint8_t *)"123456789";uint32_t c=crc32_update(0xffffffff,p,4);c=crc32_update(c,p+4,5)^0xffffffff;return c!=0xcbf43926 || crc32_bytes(p,9)!=0xcbf43926;}
int probe_corrupt_activation(void){reset_fixture();install_package(0,"A",2);install_package(0x1F0000,"B",1);codex_pet_storage_init();codex_pet_storage_release_mapping();flash_data[0x1F0000+500]^=1;return codex_pet_storage_activate(1,"B",sha)!=ESP_ERR_INVALID_CRC || s_slots[1].valid;}
#define TX_QUEUE_DEPTH 8
#define TX_WRITE_RETRIES 3
#define pdTRUE 1
#define pdMS_TO_TICKS(n) (n)
#define TINYUSB_CDC_ACM_0 0
static tx_item_t tx_queue[8];
static unsigned tx_count, tx_room, tx_output_len;
static bool tx_inject;
static char tx_output[128];
static int xQueueReceive(void *q,void *out,unsigned wait){(void)q;(void)wait;if(!tx_count)return 0;memcpy(out,&tx_queue[0],sizeof(tx_item_t));--tx_count;for(unsigned i=0;i<tx_count;++i)tx_queue[i]=tx_queue[i+1];return 1;}
static size_t tinyusb_cdcacm_write_queue(int i,const uint8_t *p,size_t n){(void)i;if(tx_inject){tx_inject=false;for(unsigned j=0;j<8;++j){memcpy(tx_queue[j].line,"NEXT\n",5);tx_queue[j].len=5;}tx_count=8;}if(n>tx_room)n=tx_room;memcpy(tx_output+tx_output_len,p,n);tx_output_len+=n;tx_room-=n;return n;}
static void tinyusb_cdcacm_write_flush(int i,unsigned wait){(void)i;(void)wait;}
TX_SOURCE
int probe_tx_congestion(void){s_tx_queue=(void *)1;s_host_online=true;s_pending_tx.len=0;s_pending_tx_offset=0;tx_count=1;tx_output_len=0;tx_room=2;tx_inject=true;memcpy(tx_queue[0].line,"FIRST\n",6);tx_queue[0].len=6;drain_tx_queue();if(s_pending_tx_offset!=2||tx_count!=8)return 1;tx_room=100;drain_tx_queue();drain_tx_queue();if(tx_output_len!=46||memcmp(tx_output,"FIRST\n",6))return 2;for(unsigned i=6;i<46;i+=5)if(memcmp(tx_output+i,"NEXT\n",5))return 3;return tx_count||s_pending_tx.len;}
'''.replace('STORAGE_SOURCE', storage.as_posix()).replace('RX_SOURCE', rx).replace('RESET_SOURCE',reset).replace('TX_SOURCE',tx)
(OUT / 'probe.c').write_text(code, encoding='utf-8')
memory = ROOT / 'tools/firmware_host/memory.c'
clang = 'D:/Android/Sdk/ndk/24.0.8215888/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe'
lld = 'C:/Espressif/tools/esp-clang/esp-19.1.2_20250312/esp-clang/bin/lld.exe'
objects=[]
for src in [OUT/'probe.c', memory]:
    obj=OUT/(src.stem+'.obj')
    subprocess.run([clang,'--target=x86_64-pc-windows-msvc','-ffreestanding','-fno-builtin','-fno-stack-protector','-I'+str(INC),'-I'+str(ROOT/'components/codex_pet/include'),'-c',str(src),'-o',str(obj)],check=True)
    objects.append(str(obj))
names=['probe_stale_slot','probe_binary_abort','probe_invalid_semantics_commit', 'probe_valid_commit','probe_crc_golden','probe_corrupt_activation','probe_tx_congestion']
dll=OUT/'probe.dll'
subprocess.run([lld,'-flavor','link','/dll','/noentry','/out:'+str(dll),*['/export:'+s for s in names],*objects],check=True)
lib=ctypes.CDLL(str(dll))
result={name:getattr(lib,name)() for name in names}
sys.path.insert(0,str(ROOT/'tools'))
import codex_tail
class SerialFragments:
    timeout=1
    def __init__(self): self.parts=iter([b'{"type":"hel',b'lo","v":5}\n'])
    def readline(self): return next(self.parts,b'')
result['fragmented_hello']=codex_tail.read_device_event(SerialFragments(),'hello',0.01)
(OUT/'results.json').write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
print(json.dumps(result,ensure_ascii=False,indent=2))
assert all(result[name] == 0 for name in names), '固件故障回归失败'
assert result['fragmented_hello'] == {'type':'hello','v':5}
