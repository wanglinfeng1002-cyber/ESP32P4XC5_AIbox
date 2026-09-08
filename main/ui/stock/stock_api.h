// -*- coding: utf-8 -*-
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ─── 数据结构 ──────────────────────────────────────── */

/** 单支股票实时行情 */
typedef struct {
    char  code[20];         ///< 股票代码 (如 000001)
    char  name[32];         ///< 股票名称 (如 平安银行)
    float current_price;    ///< 当前价格（元）
    float pre_close;        ///< 昨收价
    float pc;               ///< 涨跌幅（%）比如 +1.23 / -0.56
    float ud;               ///< 涨跌额（元）
    float high;             ///< 当日最高
    float low;              ///< 当日最低
    float open;             ///< 当日开盘
    float volume;           ///< 成交量（手）
    float amount;           ///< 成交额（元）
    char  update_time[24];  ///< 最后更新时间字符串
    bool  is_up;            ///< true=涨或平, false=跌
} stock_info_t;

/** 分时数据点(5分钟级) */
typedef struct {
    char  time[24];   ///< 时间字符串
    float price;      ///< 收盘价(当前价)
    float open;       ///< 开盘价
    float high;       ///< 最高价
    float low;        ///< 最低价
    float avg;        ///< 均价(可选,若API不提供则=price)
    float volume;     ///< 成交量
    float amount;     ///< 成交额
    float pre_close;  ///< 前收盘价(API返回的pc字段)
} stock_timeline_point_t;

/** 单根 K 线蜡烛 */
typedef struct {
    char  date[16];   ///< yyyy-MM-dd
    float open;
    float close;
    float high;
    float low;
    float volume;     ///< 成交量（手）
    float amount;     ///< 成交额（元）
    float pre_close;  ///< 前收盘价（API返回的pc字段）
} stock_kline_point_t;

/* ─── 公开接口 ──────────────────────────────────────── */

/** 模块初始化（空实现，保留扩展性）*/
esp_err_t stock_api_init(void);

/**
 * 获取单支股票实时行情（包含名称）
 * @return ESP_OK on success
 */
esp_err_t stock_api_get_realtime(const char *code, stock_info_t *out);

/**
 * 获取指数实时行情（通过 /hsindex/real/time 接口）
 * 适用于 399xxx(深市指数) 和 000xxx(沪市指数，如上证指数)
 * @return ESP_OK on success
 */
esp_err_t stock_api_get_index_realtime(const char *code, stock_info_t *out);

/**
 * 批量获取实时行情（包含股票名称 mc 字段）
 * API: GET /hsrl/ssjy_more/{licence}?stock_codes={csv}
 * 注意: ssjy 单请求接口不返回 mc，必须用此批量接口获取名称
 * @param codes_csv 逗号分隔的代码字符串
 * @param out_list  输出数组（按 codes[] 顺序对应）
 * @param codes     股票代码二维数组（用于按代码匹配）
 * @param count     股票数量
 * @return 实际写入条数
 */
int stock_api_get_realtime_batch(const char *codes_csv,
                                  stock_info_t *out_list,
                                  const char codes[][20], int count);

/**
 * 查询单支股票的名称（通过 /hslt/list 搜索）
 * 适用场景：用户新增股票时调用一次
 * @param code     6位股票代码
 * @param out_name 输出名称缓冲区
 * @param name_len 缓冲区长度
 * @return ESP_OK 找到；ESP_ERR_NOT_FOUND 不在 A 股列表（如指数）
 */
esp_err_t stock_api_get_name_by_code(const char *code, char *out_name, int name_len);


/**
 * 获取日K线历史数据
 *
 * 数据顺序：out_pts[0] = 最老，out_pts[count-1] = 最新（时间正序，适合图表从左到右绘制）
 *
 * @param code     股票代码
 * @param out_pts  输出缓冲区
 * @param max_pts  最多读取根数
 * @return 实际读取根数，0 表示失败
 */
int stock_api_get_kline(const char *code,
                         stock_kline_point_t *out_pts, int max_pts);

/**
 * 获取当日5分钟分时数据
 *
 * 股票: GET /hsstock/latest/{code}.{market}/5/n/{licence}?lt={count}
 * 指数: GET /hsindex/latest/{code}.{market}/5/{licence}?lt={count}
 *
 * 输出: out_pts[0]=最早, out_pts[n-1]=最新
 *
 * @param code     股票/指数代码
 * @param pre_close 昨收价(用于计算均价参考)
 * @param out_pts  输出缓冲区
 * @param max_pts  最多读取点数
 * @return 实际读取点数，0 表示失败
 */
int stock_api_get_timeline(const char *code, float pre_close,
                            stock_timeline_point_t *out_pts, int max_pts);

#ifdef __cplusplus
}
#endif
