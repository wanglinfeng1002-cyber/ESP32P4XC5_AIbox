// -*- coding: utf-8 -*-
/**
 * @file kline_cache.h
 * @brief 💾 日K线数据 SD 卡缓存模块
 *
 * 文件格式: /sdcard/kline/{code}.bin
 *   [magic 4字节 "KL01"] [count uint32_t] [stock_kline_point_t × count]
 *
 * 设计原则:
 *   - 开机从 SD 卡秒加载历史K线，无需等待网络
 *   - 网络拉取后增量合并并回写 SD 卡
 *   - 数据量极小(~2.4KB/支)，对 SD 卡无负担
 */
#pragma once

#include "stock_types.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KLINE_CACHE_DIR   "/sdcard/kline"
#define KLINE_CACHE_MAGIC "KL02"  /* v2: 结构体增加 pre_close 字段 */

/**
 * @brief 💾 从 SD 卡加载日K缓存
 *
 * @param code     6位股票代码
 * @param out_pts  输出缓冲区
 * @param max_pts  缓冲区最大容量
 * @return 实际读取根数，0 表示无缓存或读取失败
 */
int kline_cache_load(const char *code,
                     stock_kline_point_t *out_pts, int max_pts);

/**
 * @brief 💾 将日K数据保存到 SD 卡
 *
 * @param code   6位股票代码
 * @param pts    K线数据数组(正序: 旧→新)
 * @param count  数据根数
 * @return ESP_OK 成功
 */
esp_err_t kline_cache_save(const char *code,
                           const stock_kline_point_t *pts, int count);

/**
 * @brief 🔧 合并缓存与新拉取的K线数据
 *
 * 以日期去重，保留最新数据，输出正序(旧→新)
 * 合并结果直接写入 out_pts，调用者需保证 out_pts 容量 >= max_pts
 *
 * @param cached      SD 卡缓存数据
 * @param cached_cnt  缓存根数
 * @param fresh       网络新拉取数据
 * @param fresh_cnt   新数据根数
 * @param out_pts     合并输出缓冲区
 * @param max_pts     输出缓冲区最大容量
 * @return 合并后总根数
 */
int kline_cache_merge(const stock_kline_point_t *cached, int cached_cnt,
                      const stock_kline_point_t *fresh, int fresh_cnt,
                      stock_kline_point_t *out_pts, int max_pts);

#ifdef __cplusplus
}
#endif
