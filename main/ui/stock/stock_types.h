// -*- coding: utf-8 -*-
#pragma once
#include <stdbool.h>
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
