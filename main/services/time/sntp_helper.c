#include "sntp_helper.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

static const char *TAG = "sntp_helper";

#define FAST_NTP_PORT "123"
#define FAST_NTP_PACKET_SIZE 48
#define FAST_NTP_UNIX_DELTA 2208988800UL
#define FAST_NTP_MIN_UNIX_TIME 1735689600UL
#define FAST_NTP_RESPONSE_WAIT_MS 1000
#define FAST_NTP_RETRY_DELAY_MS 250   // 同步前收紧重试，WiFi 一上线立刻再发包
#define FAST_NTP_MAX_ROUNDS 40        // 配合更短间隔，总覆盖时间与原来相当
#define FAST_NTP_TASK_STACK 4096
#define FAST_NTP_TASK_PRIORITY 4
#define FAST_NTP_MAX_ADDRS 12

static bool s_initialized = false;
static bool s_fast_task_running = false;
static void (*s_sync_cb)(void *user_ctx) = NULL;
static void *s_sync_user_ctx = NULL;

static const char *const s_fast_ntp_servers[] = {
    "ntp.aliyun.com",
    "ntp1.aliyun.com",
    "ntp.tencent.com",
    "time1.cloud.tencent.com",
    "cn.pool.ntp.org",
};

// 硬编码 anycast IP：阿里云公共 NTP 多年稳定，首轮免 DNS 立即发包，
// 抢在 getaddrinfo 完成之前把第一包发出去。无效则被 parse_ntp_response 丢弃。
static const char *const s_fast_ntp_fallback_ips[] = {
    "203.107.6.88",   // ntp.aliyun.com / time.pool.aliyun.com anycast
    "120.25.115.20",  // 阿里云备用
};

// DNS 解析结果缓存：解析成功一次后复用，避免每轮重复串行解析（C6 链路 DNS 较慢）。
static struct sockaddr_in s_dns_cache[FAST_NTP_MAX_ADDRS];
static int s_dns_cache_count = 0;
static bool s_dns_resolved = false;

static void notify_time_synced(const char *source) {
  ESP_LOGI(TAG, "✅ %s 时间已同步", source);
  if (s_sync_cb) {
    s_sync_cb(s_sync_user_ctx);
  }
}

static void sntp_sync_cb(struct timeval *tv) {
  (void)tv;
  notify_time_synced("SNTP");
}

static bool parse_ntp_response(const uint8_t *packet, int len, time_t *unix_time) {
  if (!packet || len < FAST_NTP_PACKET_SIZE || !unix_time) return false;

  uint8_t li = (packet[0] >> 6) & 0x03;
  uint8_t mode = packet[0] & 0x07;
  uint8_t stratum = packet[1];
  if (li == 3 || mode != 4 || stratum == 0 || stratum > 15) {
    return false;
  }

  uint32_t ntp_seconds = ((uint32_t)packet[40] << 24) |
                         ((uint32_t)packet[41] << 16) |
                         ((uint32_t)packet[42] << 8) |
                         (uint32_t)packet[43];
  if (ntp_seconds <= FAST_NTP_UNIX_DELTA) return false;

  uint32_t seconds = ntp_seconds - FAST_NTP_UNIX_DELTA;
  if (seconds < FAST_NTP_MIN_UNIX_TIME) return false;

  *unix_time = (time_t)seconds;
  return true;
}

// 把硬编码 IP（免 DNS）放进 cache，只做一次。
static void seed_fallback_addrs(void) {
  static bool seeded = false;
  if (seeded) return;
  for (size_t i = 0;
       i < sizeof(s_fast_ntp_fallback_ips) / sizeof(s_fast_ntp_fallback_ips[0]) &&
       s_dns_cache_count < FAST_NTP_MAX_ADDRS;
       i++) {
    struct sockaddr_in *a = &s_dns_cache[s_dns_cache_count];
    memset(a, 0, sizeof(*a));
    a->sin_family = AF_INET;
    a->sin_port = htons(123);
    if (inet_pton(AF_INET, s_fast_ntp_fallback_ips[i], &a->sin_addr) == 1) {
      s_dns_cache_count++;
    }
  }
  seeded = true;
}

// 解析域名并追加进 cache（成功一次后置 s_dns_resolved，不再重复解析）。
static void resolve_into_cache(void) {
  if (s_dns_resolved) return;
  int added = 0;
  for (size_t i = 0;
       i < sizeof(s_fast_ntp_servers) / sizeof(s_fast_ntp_servers[0]) &&
       s_dns_cache_count < FAST_NTP_MAX_ADDRS;
       i++) {
    struct addrinfo hints = {
        .ai_family = AF_INET,
        .ai_socktype = SOCK_DGRAM,
        .ai_protocol = IPPROTO_UDP,
    };
    struct addrinfo *res = NULL;
    int err = getaddrinfo(s_fast_ntp_servers[i], FAST_NTP_PORT, &hints, &res);
    if (err != 0 || !res) {
      continue;  // 没网时静默失败，靠硬编码 IP 兜底
    }
    memcpy(&s_dns_cache[s_dns_cache_count], res->ai_addr,
           sizeof(struct sockaddr_in));
    s_dns_cache_count++;
    added++;
    freeaddrinfo(res);
  }
  if (added > 0) {
    s_dns_resolved = true;  // DNS 解析成功，后续轮次直接复用 cache
    ESP_LOGI(TAG, "🌐 快速 SNTP 已解析 %d 个服务器并缓存", added);
  }
}

static bool fast_sntp_query_once(void) {
  seed_fallback_addrs();   // 硬编码 IP：免 DNS，永远有目标可发
  resolve_into_cache();    // 域名解析（仅首次成功前尝试），结果缓存复用
  int count = s_dns_cache_count;
  if (count <= 0) return false;

  int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
  if (sock < 0) {
    ESP_LOGW(TAG, "⚠️ 快速 SNTP socket 创建失败: errno=%d", errno);
    return false;
  }

  struct timeval timeout = {
      .tv_sec = 0,
      .tv_usec = 200 * 1000,
  };
  setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

  uint8_t request[FAST_NTP_PACKET_SIZE] = {0};
  request[0] = 0x1B;  // 📡 LI=0, VN=3, Mode=client
  for (int i = 0; i < count; i++) {
    sendto(sock, request, sizeof(request), 0,
           (const struct sockaddr *)&s_dns_cache[i], sizeof(s_dns_cache[i]));
    // 没网时 sendto 会失败，属正常（靠后续轮次重发），不刷屏告警
  }

  TickType_t start = xTaskGetTickCount();
  TickType_t wait_ticks = pdMS_TO_TICKS(FAST_NTP_RESPONSE_WAIT_MS);
  while ((xTaskGetTickCount() - start) < wait_ticks) {
    uint8_t response[FAST_NTP_PACKET_SIZE];
    struct sockaddr_in from;
    socklen_t from_len = sizeof(from);
    int len = recvfrom(sock, response, sizeof(response), 0,
                       (struct sockaddr *)&from, &from_len);
    if (len <= 0) continue;

    time_t unix_time = 0;
    if (!parse_ntp_response(response, len, &unix_time)) {
      ESP_LOGW(TAG, "⚠️ 快速 SNTP 收到无效响应: len=%d", len);
      continue;
    }

    struct timeval tv = {
        .tv_sec = unix_time,
        .tv_usec = 0,
    };
    if (settimeofday(&tv, NULL) == 0) {
      char addr[INET_ADDRSTRLEN] = {0};
      inet_ntop(AF_INET, &from.sin_addr, addr, sizeof(addr));
      ESP_LOGI(TAG, "⚡ 快速 SNTP 首包命中: %s", addr[0] ? addr : "unknown");
      close(sock);
      notify_time_synced("快速 SNTP");
      return true;
    }

    ESP_LOGW(TAG, "⚠️ 快速 SNTP 设置时间失败: errno=%d", errno);
  }

  close(sock);
  return false;
}

static void fast_sntp_task(void *arg) {
  (void)arg;
  for (int round = 0; round < FAST_NTP_MAX_ROUNDS; round++) {
    if (sntp_helper_is_synced()) {
      break;
    }
    if (fast_sntp_query_once()) {
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(FAST_NTP_RETRY_DELAY_MS));
  }

  s_fast_task_running = false;
  vTaskDelete(NULL);
}

static void start_fast_sntp_task(void) {
  if (s_fast_task_running || sntp_helper_is_synced()) {
    return;
  }
  BaseType_t ok = xTaskCreate(fast_sntp_task, "fast_sntp",
                              FAST_NTP_TASK_STACK, NULL,
                              FAST_NTP_TASK_PRIORITY, NULL);
  if (ok == pdPASS) {
    s_fast_task_running = true;
    ESP_LOGI(TAG, "⚡ 快速 SNTP 并发首包任务已启动");
  } else {
    ESP_LOGW(TAG, "⚠️ 快速 SNTP 任务创建失败");
  }
}

void sntp_helper_set_sync_cb(void (*cb)(void *user_ctx), void *user_ctx) {
  s_sync_cb = cb;
  s_sync_user_ctx = user_ctx;
}

esp_err_t sntp_helper_init(void) {
  if (s_initialized) {
    start_fast_sntp_task();
    return ESP_OK;
  }

  // 时区先设置好，让主页即使在 SNTP 完成前也能用正确本地时区显示。
  setenv("TZ", "CST-8", 1);
  tzset();

  // 🌐 标准 SNTP 作为长期校准，多服务器备用；快速首包任务负责并发抢先校时。
  esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
      3, ESP_SNTP_SERVER_LIST("ntp.aliyun.com", "cn.pool.ntp.org",
                              "ntp1.aliyun.com"));
  cfg.sync_cb = sntp_sync_cb;
  cfg.start = true;
  cfg.server_from_dhcp = false;
  cfg.renew_servers_after_new_IP = true;

  esp_err_t err = esp_netif_sntp_init(&cfg);
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    ESP_LOGE(TAG, "❌ esp_netif_sntp_init: %s", esp_err_to_name(err));
    return err;
  }

  s_initialized = true;
  start_fast_sntp_task();
  ESP_LOGI(TAG, "🕒 SNTP 已启动 (TZ=CST-8, servers: ntp.aliyun.com 等)");
  return ESP_OK;
}

bool sntp_helper_is_synced(void) {
  time_t now = 0;
  struct tm tm_now;
  time(&now);
  localtime_r(&now, &tm_now);
  return tm_now.tm_year >= (2025 - 1900);
}
