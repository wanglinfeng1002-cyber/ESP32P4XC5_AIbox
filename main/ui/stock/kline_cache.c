// -*- coding: utf-8 -*-
/**
 * @file kline_cache.c
 * @brief 💾 日K线数据 SD 卡缓存模块
 *
 * 文件路径: /sdcard/kline/{code}.bin
 * 文件格式: [magic "KL01" 4B] [count uint32_t 4B] [data × count]
 */
#include "kline_cache.h"
static inline bool sd_scanner_is_mounted(void) { return false; }
#include "esp_log.h"
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>

static const char *TAG = "kline_cache";

/* ── 内部工具 ── */

/** 确保 /sdcard/kline 目录存在 */
static esp_err_t _ensure_dir(void) {
    struct stat st;
    if (stat(KLINE_CACHE_DIR, &st) == 0) return ESP_OK;
    /* 目录不存在，创建 */
    if (mkdir(KLINE_CACHE_DIR, 0775) != 0) {
        ESP_LOGE(TAG, "❌ 创建目录失败: %s", KLINE_CACHE_DIR);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "📄 创建缓存目录: %s", KLINE_CACHE_DIR);
    return ESP_OK;
}

/** 拼接文件路径 */
static void _make_path(char *buf, int buf_sz, const char *code) {
    snprintf(buf, buf_sz, "%s/%s.bin", KLINE_CACHE_DIR, code);
}

/* ════════════════════════════════════════════════════
   公开接口
   ════════════════════════════════════════════════════ */

int kline_cache_load(const char *code,
                     stock_kline_point_t *out_pts, int max_pts) {
    if (!code || !out_pts || max_pts <= 0) return 0;
    if (!sd_scanner_is_mounted()) {
        ESP_LOGD(TAG, "💾 SD 卡未挂载，跳过缓存加载");
        return 0;
    }

    char path[64];
    _make_path(path, sizeof(path), code);

    FILE *f = fopen(path, "rb");
    if (!f) return 0;  /* 无缓存文件，静默返回 */

    /* 读取文件头 */
    char magic[4];
    uint32_t count = 0;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, KLINE_CACHE_MAGIC, 4) != 0) {
        ESP_LOGW(TAG, "⚠️ 缓存文件格式错误: %s", path);
        fclose(f);
        return 0;
    }
    if (fread(&count, sizeof(uint32_t), 1, f) != 1) {
        fclose(f);
        return 0;
    }

    /* 限制读取数量 */
    int to_read = (int)count;
    if (to_read > max_pts) to_read = max_pts;

    size_t rd = fread(out_pts, sizeof(stock_kline_point_t), to_read, f);
    fclose(f);

    ESP_LOGI(TAG, "💾 加载K线缓存: %s, %d 根 [%s ~ %s]",
             code, (int)rd,
             rd > 0 ? out_pts[0].date : "?",
             rd > 0 ? out_pts[rd - 1].date : "?");
    return (int)rd;
}

esp_err_t kline_cache_save(const char *code,
                           const stock_kline_point_t *pts, int count) {
    if (!code || !pts || count <= 0) return ESP_ERR_INVALID_ARG;
    if (!sd_scanner_is_mounted()) {
        ESP_LOGD(TAG, "💾 SD 卡未挂载，跳过缓存保存");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = _ensure_dir();
    if (ret != ESP_OK) return ret;

    char path[64];
    _make_path(path, sizeof(path), code);

    FILE *f = fopen(path, "wb");
    if (!f) {
        ESP_LOGE(TAG, "❌ 打开文件写入失败: %s", path);
        return ESP_FAIL;
    }

    /* 写入文件头 */
    fwrite(KLINE_CACHE_MAGIC, 1, 4, f);
    uint32_t cnt = (uint32_t)count;
    fwrite(&cnt, sizeof(uint32_t), 1, f);

    /* 写入数据 */
    fwrite(pts, sizeof(stock_kline_point_t), count, f);
    fclose(f);

    ESP_LOGI(TAG, "💾 保存K线缓存: %s, %d 根 [%s ~ %s]",
             code, count,
             pts[0].date, pts[count - 1].date);
    return ESP_OK;
}

int kline_cache_merge(const stock_kline_point_t *cached, int cached_cnt,
                      const stock_kline_point_t *fresh, int fresh_cnt,
                      stock_kline_point_t *out_pts, int max_pts) {
    if (!out_pts || max_pts <= 0) return 0;

    /* 无缓存，直接用新数据 */
    if (!cached || cached_cnt <= 0) {
        int n = fresh_cnt < max_pts ? fresh_cnt : max_pts;
        if (fresh && n > 0) memcpy(out_pts, fresh, n * sizeof(stock_kline_point_t));
        return n;
    }
    /* 无新数据，直接用缓存 */
    if (!fresh || fresh_cnt <= 0) {
        int n = cached_cnt < max_pts ? cached_cnt : max_pts;
        memcpy(out_pts, cached, n * sizeof(stock_kline_point_t));
        return n;
    }

    /*
     * 合并策略:
     * 两组数据都是正序(旧→新)。
     * 找到 fresh 中最老日期在 cached 中的位置，
     * 取 cached 中该位置之前的数据 + 全部 fresh 数据。
     * 这样 fresh 覆盖重叠部分(以最新拉取为准)。
     */
    const char *fresh_oldest = fresh[0].date;

    /* 在 cached 中找到第一个 >= fresh_oldest 的位置 */
    int cut = cached_cnt;  /* 默认保留全部缓存 */
    for (int i = 0; i < cached_cnt; i++) {
        if (strcmp(cached[i].date, fresh_oldest) >= 0) {
            cut = i;
            break;
        }
    }

    int total = 0;

    /* 复制 cached 中 fresh 之前的旧数据 */
    int old_part = cut < max_pts ? cut : max_pts;
    if (old_part > 0) {
        memcpy(out_pts, cached, old_part * sizeof(stock_kline_point_t));
        total = old_part;
    }

    /* 追加全部 fresh 数据 */
    int new_part = fresh_cnt;
    if (total + new_part > max_pts) new_part = max_pts - total;
    if (new_part > 0) {
        memcpy(out_pts + total, fresh, new_part * sizeof(stock_kline_point_t));
        total += new_part;
    }

    /* 如果总量超过 max_pts，只保留最新的 max_pts 根 */
    if (total > max_pts) {
        int skip = total - max_pts;
        memmove(out_pts, out_pts + skip, max_pts * sizeof(stock_kline_point_t));
        total = max_pts;
    }

    ESP_LOGI(TAG, "📊 合并K线: 缓存%d + 新%d → %d 根", cached_cnt, fresh_cnt, total);
    return total;
}
