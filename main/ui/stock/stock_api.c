// -*- coding: utf-8 -*-
/**
 * @file stock_api.c
 * @brief 📡 股票数据 API 客户端 (基于 Mairui API)
 *
 * 接口说明:
 *   实时行情: GET /hsrl/ssjy/{code}/{licence}
 *             返回 { dm, mc, p, pc, ud, o, h, l, yc, t, ... }
 *
 *   日K线:    GET /hszbl/fsjy/{code}/d/{licence}?lt={count}
 *             返回 [ { d, o, c, h, l, v, e }, ... ] 按日期正序(旧→新)
 *
 * 设计原则:
 *   - HTTP 响应通过事件回调动态累积，防止固定 buffer 溢出
 *   - 所有 cJSON 对象在函数退出前保证释放
 *   - K 线数据输出：out_pts[0]=最老，out_pts[n-1]=最新（正序，适合图表）
 */
#include "stock_api.h"
#include "../desktop_services.h"

#include "cJSON.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdlib.h>
#include <string.h>

static const char *TAG = "stock_api";
static SemaphoreHandle_t s_api_mutex = NULL;

static void api_lock(void) {
    static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    if (!s_api_mutex) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        taskENTER_CRITICAL(&mux);
        if (!s_api_mutex) {
            s_api_mutex = m;
            m = NULL;
        }
        taskEXIT_CRITICAL(&mux);
        if (m) vSemaphoreDelete(m);
    }
    if (s_api_mutex) {
        xSemaphoreTake(s_api_mutex, portMAX_DELAY);
    }
}

static void api_unlock(void) {
    if (s_api_mutex) {
        xSemaphoreGive(s_api_mutex);
    }
}

#define HTTP_MAX_BUF_RT    (16 * 1024)   // 16 KB: 实时行情（单支）
#define HTTP_MAX_BUF_KLINE (256 * 1024)  // 256 KB: K线（分配自 PSRAM）
#define HTTP_TIMEOUT_MS    4000          // ⚡ 页面退出后最多短时间等待网络返回，避免拖慢其它页面

/* ─────────────────────────────────────────────────────────────────────
   HTTP 接收上下文
   ──────────────────────────────────────────────────────────────────── */
typedef struct {
    char   *buf;
    int     used;
    int     capacity;
    bool    overflow;
} http_ctx_t;

static esp_err_t _http_event_handler(esp_http_client_event_t *evt) {
    http_ctx_t *ctx = (http_ctx_t *)evt->user_data;
    if (!ctx) return ESP_OK;

    switch (evt->event_id) {
        case HTTP_EVENT_ON_DATA:
            if (ctx->overflow) break;
            if (ctx->used + evt->data_len >= ctx->capacity - 1) {
                ESP_LOGW(TAG, "⚠️ HTTP 响应体超出 %d 字节上限，截断", ctx->capacity);
                ctx->overflow = true;
                break;
            }
            memcpy(ctx->buf + ctx->used, evt->data, evt->data_len);
            ctx->used += evt->data_len;
            ctx->buf[ctx->used] = '\0';
            break;
        default:
            break;
    }
    return ESP_OK;
}

/**
 * 向 Mairui API 发起 GET 请求并解析 JSON
 * 调用者需负责 cJSON_Delete(*out_json)
 * @param buf_size 自定义接收 buffer 大小（内部自动任选 PSRAM）
 */
static esp_err_t api_get_json(const char *path, cJSON **out_json, int buf_size) {
    if (!DESKTOP_STOCK_BASE_URL[0] || !DESKTOP_STOCK_LICENCE[0]) return ESP_ERR_INVALID_STATE;
    char url[384] = {0};
    int written = snprintf(url, sizeof(url), "%s%s", DESKTOP_STOCK_BASE_URL, path);
    if (written < 0 || (size_t)written >= sizeof(url)) return ESP_ERR_INVALID_SIZE;

    /* 优先从 PSRAM 分配，降频堆 OOM 风险 */
    char *buf = heap_caps_malloc(buf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = malloc(buf_size);
    if (!buf) {
        ESP_LOGE(TAG, "❌ 内存分配失败 (%d 字节)", buf_size);
        return ESP_ERR_NO_MEM;
    }
    buf[0] = '\0';

    http_ctx_t ctx = {
        .buf      = buf,
        .used     = 0,
        .capacity = buf_size,
        .overflow = false,
    };

    esp_http_client_config_t cfg = {
        .url            = url,
        .method         = HTTP_METHOD_GET,
        .timeout_ms     = HTTP_TIMEOUT_MS,
        .event_handler  = _http_event_handler,
        .user_data      = &ctx,
        .buffer_size    = 2048,
        .keep_alive_enable = false,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        ESP_LOGE(TAG, "❌ esp_http_client_init 失败");
        free(buf);
        return ESP_FAIL;
    }

    esp_err_t ret   = esp_http_client_perform(client);
    int       status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "❌ HTTP 请求失败: %s", esp_err_to_name(ret));
        free(buf);
        return ret;
    }
    if (status != 200) {
        ESP_LOGE(TAG, "股票服务返回 HTTP %d", status);
        free(buf);
        return ESP_FAIL;
    }
    if (ctx.used == 0) {
        ESP_LOGE(TAG, "❌ 空响应体");
        free(buf);
        return ESP_FAIL;
    }

    cJSON *json = cJSON_Parse(buf);
    free(buf);  // cJSON 内部有独立拷贝，立即释放原始 buffer

    if (!json) {
        ESP_LOGE(TAG, "股票服务响应 JSON 解析失败");
        return ESP_FAIL;
    }

    *out_json = json;
    return ESP_OK;
}

/* ─────────────────────────────────────────────────────────────────────
   公开接口实现
   ──────────────────────────────────────────────────────────────────── */

esp_err_t stock_api_init(void) {
    if (!DESKTOP_STOCK_BASE_URL[0] || !DESKTOP_STOCK_LICENCE[0]) return ESP_ERR_INVALID_STATE;
    return ESP_OK;
}

/**
 * 查询单支股票的名称
 * API: GET /hsstock/instrument/{code}/{licence}
 * 返回: [{..."name":"平安银行"..."ii":"000001"...}]
 * 调用场景：用户新增股票时调用一次，之后不再重复查询
 *
 * @param code     6位股票代码
 * @param out_name 输出名称缓冲区
 * @param name_len 缓冲区长度
 * @return ESP_OK 找到名称；ESP_ERR_NOT_FOUND 未找到
 */
esp_err_t stock_api_get_name_by_code(const char *code, char *out_name, int name_len) {
    if (!code || !out_name || name_len <= 0) return ESP_ERR_INVALID_ARG;

    char path[128];
    /* 轻量接口，只返回该股票的基础信息，16KB足够 */
    snprintf(path, sizeof(path), "/hsstock/instrument/%s/%s", code, DESKTOP_STOCK_LICENCE);
    ESP_LOGI(TAG, "🔍 查询 %s 股票名称...", code);

    cJSON *json = NULL;
    esp_err_t err = api_get_json(path, &json, HTTP_MAX_BUF_RT);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "❌ instrument 请求失败: %s", esp_err_to_name(err));
        return err;
    }

    /* 返回格式可能是对象或单元素数组 */
    cJSON *item = cJSON_IsArray(json) ? cJSON_GetArrayItem(json, 0) : json;
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    if (item) {
        cJSON *nm = cJSON_GetObjectItem(item, "name");
        if (nm && nm->valuestring && strlen(nm->valuestring) > 0) {
            snprintf(out_name, name_len, "%s", nm->valuestring);
            ESP_LOGI(TAG, "  ✅ %s -> %s", code, out_name);
            ret = ESP_OK;
        } else {
            ESP_LOGW(TAG, "股票信息缺少名称字段");
        }
    }

    cJSON_Delete(json);
    return ret;
}





/**
 * 批量获取实时行情（包含股票名称）
 * API: GET /hsrl/ssjy_more/{licence}?stock_codes={csv}
 * 返回: [{"dm":"代码","mc":"名称","p":价格,"pc":涨跌幅,"ud":涨跌额,
 *              "o":开盘,"h":最高,"l":最低,"yc":昨收,"t":时间}, ...]
 *
 * @param codes_csv 逗号分隔的股票代码字符串
 * @param out_list  输出数据，按 codes_csv 内的顺序对应
 * @param codes     各个股票代码数组（用于按代码匹配）
 * @param count     股票数量
 * @return 实际写入条数
 */
int stock_api_get_realtime_batch(const char *codes_csv,
                                  stock_info_t *out_list,
                                  const char codes[][20], int count) {
    if (!codes_csv || !out_list || count <= 0) return 0;

    char path[512];
    snprintf(path, sizeof(path),
             "/hsrl/ssjy_more/%s?stock_codes=%s", DESKTOP_STOCK_LICENCE, codes_csv);

    cJSON *json = NULL;
    esp_err_t err = api_get_json(path, &json, HTTP_MAX_BUF_RT);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "❌ 批量行情请求失败: %s", esp_err_to_name(err));
        return 0;
    }

    if (!cJSON_IsArray(json)) {
        ESP_LOGE(TAG, "批量行情响应格式错误");
        cJSON_Delete(json);
        return 0;
    }


    int written = 0;
    int arr_sz  = cJSON_GetArraySize(json);

    /* 按代码均匹配（查 dm 字段）*/
    for (int si = 0; si < count; si++) {
        for (int ai = 0; ai < arr_sz; ai++) {
            cJSON *item = cJSON_GetArrayItem(json, ai);
            if (!item) continue;

            cJSON *dm = cJSON_GetObjectItem(item, "dm");
            if (!dm || !dm->valuestring) continue;

            /* 前6位匹配 */
            if (strncmp(dm->valuestring, codes[si], 6) != 0) continue;

            stock_info_t *out = &out_list[si];
            memset(out, 0, sizeof(*out));
            strncpy(out->code, codes[si], sizeof(out->code) - 1);

            cJSON *mc = cJSON_GetObjectItem(item, "mc");
            cJSON *p  = cJSON_GetObjectItem(item, "p");
            cJSON *pc = cJSON_GetObjectItem(item, "pc");
            cJSON *ud = cJSON_GetObjectItem(item, "ud");
            cJSON *o  = cJSON_GetObjectItem(item, "o");
            cJSON *h  = cJSON_GetObjectItem(item, "h");
            cJSON *l  = cJSON_GetObjectItem(item, "l");
            cJSON *yc = cJSON_GetObjectItem(item, "yc");
            cJSON *t  = cJSON_GetObjectItem(item, "t");
            cJSON *v  = cJSON_GetObjectItem(item, "v");
            cJSON *cje = cJSON_GetObjectItem(item, "cje");

            if (mc && mc->valuestring)
                strncpy(out->name, mc->valuestring, sizeof(out->name) - 1);
            if (p)  out->current_price = (float)p->valuedouble;
            if (pc) out->pc            = (float)pc->valuedouble;
            if (ud) out->ud            = (float)ud->valuedouble;
            if (o)  out->open          = (float)o->valuedouble;
            if (h)  out->high          = (float)h->valuedouble;
            if (l)  out->low           = (float)l->valuedouble;
            if (yc) out->pre_close     = (float)yc->valuedouble;
            if (t && t->valuestring)
                strncpy(out->update_time, t->valuestring, sizeof(out->update_time) - 1);
            if (v)   out->volume  = (float)v->valuedouble;
            if (cje) out->amount  = (float)cje->valuedouble;
            out->is_up = (out->pc >= 0.0f);

            written++;
            break;
        }
    }

    cJSON_Delete(json);
    ESP_LOGI(TAG, "📊 批量行情完成: 匹配 %d 支(共请求 %d 支股票)", written, count);
    return written;
}

/**
 * 获取单支股票实时行情
 * API: GET /hsrl/ssjy/{code}/{licence}
 * 注: 此接口不返回股票名称(mc)，若需要名称请用批量接口
 */
esp_err_t stock_api_get_realtime(const char *code, stock_info_t *out) {
    if (!code || !out) return ESP_ERR_INVALID_ARG;

    char path[192];
    snprintf(path, sizeof(path), "/hsrl/ssjy/%s/%s", code, DESKTOP_STOCK_LICENCE);

    cJSON *json = NULL;
    esp_err_t err = api_get_json(path, &json, HTTP_MAX_BUF_RT);
    if (err != ESP_OK) return err;

    cJSON *item = cJSON_IsArray(json) ? cJSON_GetArrayItem(json, 0) : json;
    if (!item) {
        cJSON_Delete(json);
        return ESP_FAIL;
    }

    memset(out, 0, sizeof(*out));
    strncpy(out->code, code, sizeof(out->code) - 1);

    cJSON *p  = cJSON_GetObjectItem(item, "p");
    cJSON *pc = cJSON_GetObjectItem(item, "pc");
    cJSON *ud = cJSON_GetObjectItem(item, "ud");
    cJSON *o  = cJSON_GetObjectItem(item, "o");
    cJSON *h  = cJSON_GetObjectItem(item, "h");
    cJSON *l  = cJSON_GetObjectItem(item, "l");
    cJSON *yc = cJSON_GetObjectItem(item, "yc");
    cJSON *t  = cJSON_GetObjectItem(item, "t");
    cJSON *v  = cJSON_GetObjectItem(item, "v");
    cJSON *cje = cJSON_GetObjectItem(item, "cje");

    if (p)  out->current_price = (float)p->valuedouble;
    if (pc) out->pc            = (float)pc->valuedouble;
    if (ud) out->ud            = (float)ud->valuedouble;
    if (o)  out->open          = (float)o->valuedouble;
    if (h)  out->high          = (float)h->valuedouble;
    if (l)  out->low           = (float)l->valuedouble;
    if (yc) out->pre_close     = (float)yc->valuedouble;
    if (t && t->valuestring)
        strncpy(out->update_time, t->valuestring, sizeof(out->update_time) - 1);
    if (v)   out->volume  = (float)v->valuedouble;
    if (cje) out->amount  = (float)cje->valuedouble;
    out->is_up = (out->pc >= 0.0f);

    cJSON_Delete(json);
    return ESP_OK;
}


/**
 * 获取指数实时行情
 *
 * API: GET /hsindex/real/time/{指数代码.市场}/{licence}
 *
 * 指数代码规则:
 *   - 399xxx → 深市指数 → .SZ
 *   - 000xxx → 沪市指数 → .SH (如 000001.SH = 上证指数)
 *
 * 注意: 本函数仅用于指数代码，普通股票请用 stock_api_get_realtime()
 */
esp_err_t stock_api_get_index_realtime(const char *code, stock_info_t *out) {
    if (!code || !out) return ESP_ERR_INVALID_ARG;

    /* 判断市场后缀 */
    const char *market = "SZ";
    if (code[0] == '0' && code[1] == '0' && code[2] == '0') {
        market = "SH";  /* 000xxx 沪市指数 */
    }

    char path[192];
    snprintf(path, sizeof(path), "/hsindex/real/time/%s.%s/%s",
             code, market, DESKTOP_STOCK_LICENCE);

    ESP_LOGI(TAG, "📡 指数实时: %s.%s", code, market);

    cJSON *json = NULL;
    esp_err_t err = api_get_json(path, &json, HTTP_MAX_BUF_RT);
    if (err != ESP_OK) return err;

    cJSON *item = cJSON_IsArray(json) ? cJSON_GetArrayItem(json, 0) : json;
    if (!item) {
        cJSON_Delete(json);
        return ESP_FAIL;
    }

    memset(out, 0, sizeof(*out));
    snprintf(out->code, sizeof(out->code), "%s", code);

    cJSON *p   = cJSON_GetObjectItem(item, "p");
    cJSON *pc  = cJSON_GetObjectItem(item, "pc");
    cJSON *ud  = cJSON_GetObjectItem(item, "ud");
    cJSON *o   = cJSON_GetObjectItem(item, "o");
    cJSON *h   = cJSON_GetObjectItem(item, "h");
    cJSON *l   = cJSON_GetObjectItem(item, "l");
    cJSON *yc  = cJSON_GetObjectItem(item, "yc");
    cJSON *t   = cJSON_GetObjectItem(item, "t");
    cJSON *v   = cJSON_GetObjectItem(item, "v");
    cJSON *cje = cJSON_GetObjectItem(item, "cje");

    if (p)  out->current_price = (float)p->valuedouble;
    if (pc) out->pc            = (float)pc->valuedouble;
    if (ud) out->ud            = (float)ud->valuedouble;
    if (o)  out->open          = (float)o->valuedouble;
    if (h)  out->high          = (float)h->valuedouble;
    if (l)  out->low           = (float)l->valuedouble;
    if (yc) out->pre_close     = (float)yc->valuedouble;
    if (t && t->valuestring)
        snprintf(out->update_time, sizeof(out->update_time), "%s", t->valuestring);
    if (v)   out->volume  = (float)v->valuedouble;
    if (cje) out->amount  = (float)cje->valuedouble;
    out->is_up = (out->pc >= 0.0f);

    cJSON_Delete(json);
    return ESP_OK;
}


/**
 * 获取日K线历史数据
 *
 * 股票: GET /hsstock/history/{code}.{market}/d/b/{licence}?lt={count}
 * 指数: GET /hsindex/history/{code}.{market}/d/{licence}?lt={count}
 *
 * 指数代码识别规则（根据 Mairui API 文档）:
 *   - 深市指数: 399xxx → 市场后缀 .SZ
 *   - 沪市指数: 需要显式传入（本项目默认自选股无沪市指数）
 *
 * 普通股票市场判断:
 *   - 6开头 → 沪市 .SH
 *   - 0/3开头 → 深市 .SZ
 *
 * 输出: out_pts[0]=最老, out_pts[n-1]=最新，供图表从左到右渲染
 */
static int stock_api_get_kline_locked(const char *code,
                         stock_kline_point_t *out_pts, int max_pts) {
    if (!code || !out_pts || max_pts <= 0) return 0;

    char path[256];

    /* 判断指数代码:
     *   399xxx → 深圳指数 → /hsindex/history/{code}.SZ/d/{licence}
     *   其余   → 普通 A 股 → /hsstock/history/{code}.{market}/d/b/{licence}
     *
     * 注意: 000001 是平安银行(深市股票)，不是上证指数 */
    bool is_sz_index = (strncmp(code, "399", 3) == 0);

    if (is_sz_index) {
        snprintf(path, sizeof(path),
                 "/hsindex/history/%s.SZ/d/%s?lt=%d", code, DESKTOP_STOCK_LICENCE, max_pts + 5);
    } else {
        /* 普通 A 股: 根据代码首位判断市场 */
        const char *market = "SZ";  /* 默认深市 */
        if (code[0] == '6') market = "SH";  /* 6开头为沪市 */
        snprintf(path, sizeof(path),
                 "/hsstock/history/%s.%s/d/n/%s?lt=%d", code, market, DESKTOP_STOCK_LICENCE, max_pts + 5);
    }

    cJSON *json = NULL;
    esp_err_t err = api_get_json(path, &json, HTTP_MAX_BUF_KLINE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "❌ K线请求失败 %s: %s", code, esp_err_to_name(err));
        return 0;
    }


    int count = 0;

    if (!cJSON_IsArray(json)) {
        /* 有时 API 返回错误 JSON 对象，打印前8字节帮助诊断 */
        ESP_LOGE(TAG, "K线响应格式错误");
        cJSON_Delete(json);
        return 0;
    }

    int arr_sz = cJSON_GetArraySize(json);
    ESP_LOGI(TAG, "📉 K线 %s: API 返回 %d 条", code, arr_sz);

    if (arr_sz == 0) {
        cJSON_Delete(json);
        return 0;
    }

    /* API 数据是正序（旧→新），若超过 max_pts 只取最新的 max_pts 条 */
    int start_idx = (arr_sz > max_pts) ? (arr_sz - max_pts) : 0;

    for (int i = start_idx; i < arr_sz && count < max_pts; i++) {
        cJSON *item = cJSON_GetArrayItem(json, i);
        if (!item) continue;

        /* 兼容 t(旧) 和 d(新) 两种日期字段名 */
        cJSON *t = cJSON_GetObjectItem(item, "t");
        if (!t) t = cJSON_GetObjectItem(item, "d");

        cJSON *o = cJSON_GetObjectItem(item, "o");
        cJSON *c = cJSON_GetObjectItem(item, "c");
        cJSON *h = cJSON_GetObjectItem(item, "h");
        cJSON *l = cJSON_GetObjectItem(item, "l");
        cJSON *v = cJSON_GetObjectItem(item, "v");
        cJSON *a = cJSON_GetObjectItem(item, "a");
        cJSON *pc = cJSON_GetObjectItem(item, "pc");

        /* 核心 OHLC 必须存在 */
        if (!o || !c || !h || !l) {
            ESP_LOGD(TAG, "跳过第%d条: 缺少OHLC字段", i);
            continue;
        }

        stock_kline_point_t *pt = &out_pts[count];
        memset(pt, 0, sizeof(*pt));

        /* 日期：可能是字符串或数字 */
        if (t) {
            if (t->valuestring)
                strncpy(pt->date, t->valuestring, sizeof(pt->date) - 1);
            else
                snprintf(pt->date, sizeof(pt->date), "%d", (int)t->valuedouble);
        }

        pt->open   = (float)o->valuedouble;
        pt->close  = (float)c->valuedouble;
        pt->high   = (float)h->valuedouble;
        pt->low    = (float)l->valuedouble;
        pt->volume = v  ? (float)v->valuedouble  : 0.0f;
        pt->amount = a  ? (float)a->valuedouble  : 0.0f;
        pt->pre_close = pc ? (float)pc->valuedouble : 0.0f;

        count++;
    }

    cJSON_Delete(json);
    ESP_LOGI(TAG, "📉 K线 %s: 解析 %d 根  [%s ~ %s]",
             code, count,
             count > 0 ? out_pts[0].date       : "?",
             count > 0 ? out_pts[count-1].date : "?");
    return count;
}

int stock_api_get_kline(const char *code,
                         stock_kline_point_t *out_pts, int max_pts) {
    api_lock();
    int ret = stock_api_get_kline_locked(code, out_pts, max_pts);
    api_unlock();
    return ret;
}

/**
 * 获取当日5分钟分时数据
 *
 * 股票: GET /hsstock/history/{code}.{market}/5/n/{licence}?lt={count}
 * 指数: GET /hsindex/history/{code}.{market}/5/{licence}?lt={count}
 *
 * 注意: latest 接口 lt 上限仅 5 条, 改用 history 接口无此限制
 * 返回字段: t(时间), o(开), h(高), l(低), c(收), v(量), a(额), pc(前收)
 */
static int stock_api_get_timeline_locked(const char *code, float pre_close,
                            stock_timeline_point_t *out_pts, int max_pts) {
    if (!code || !out_pts || max_pts <= 0) return 0;

    char path[256];
    bool is_sz_index = (strncmp(code, "399", 3) == 0);
    int request_pts = max_pts * 2;
    if (request_pts < max_pts) request_pts = max_pts;
    if (request_pts > 120) request_pts = 120;

    if (is_sz_index) {
        /* 指数: /hsindex/history/{code}.SZ/5/{licence}?lt={count}
         * 5分钟级别分时, 一天约48个点；多拉几天后只保留最新交易日 */
        snprintf(path, sizeof(path),
                 "/hsindex/history/%s.SZ/5/%s?lt=%d",
                 code, DESKTOP_STOCK_LICENCE, request_pts);
    } else {
        /* 普通股票: /hsstock/history/{code}.{market}/5/n/{licence}?lt={count}
         * 5分钟级别分时, 一天约48个点；多拉几天后只保留最新交易日 */
        const char *market = "SZ";
        if (code[0] == '6') market = "SH";
        snprintf(path, sizeof(path),
                 "/hsstock/history/%s.%s/5/n/%s?lt=%d",
                 code, market, DESKTOP_STOCK_LICENCE, request_pts);
    }


    cJSON *json = NULL;
    esp_err_t err = api_get_json(path, &json, HTTP_MAX_BUF_KLINE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "❌ 分时请求失败 %s: %s", code, esp_err_to_name(err));
        return 0;
    }

    if (!cJSON_IsArray(json)) {
        ESP_LOGE(TAG, "分时响应格式错误");
        cJSON_Delete(json);
        return 0;
    }

    int arr_sz = cJSON_GetArraySize(json);
    int count  = 0;

    char latest_day[11] = {0};
    for (int i = arr_sz - 1; i >= 0; i--) {
        cJSON *item = cJSON_GetArrayItem(json, i);
        if (!item) continue;
        cJSON *t = cJSON_GetObjectItem(item, "t");
        cJSON *c = cJSON_GetObjectItem(item, "c");
        if (!t || !t->valuestring || strlen(t->valuestring) < 10 || !c) continue;
        memcpy(latest_day, t->valuestring, 10);
        latest_day[10] = '\0';
        break;
    }

    if (latest_day[0] == '\0') {
        ESP_LOGE(TAG, "❌ 分时响应缺少有效交易日");
        cJSON_Delete(json);
        return 0;
    }

    float cum_volume = 0.0f;
    float cum_amount = 0.0f;
    int skipped_old_days = 0;

    /* 只保留最新交易日，避免把昨天和今天连成一条假分时线 */
    for (int i = 0; i < arr_sz && count < max_pts; i++) {
        cJSON *item = cJSON_GetArrayItem(json, i);
        if (!item) continue;

        cJSON *t  = cJSON_GetObjectItem(item, "t");
        cJSON *o  = cJSON_GetObjectItem(item, "o");
        cJSON *h  = cJSON_GetObjectItem(item, "h");
        cJSON *l  = cJSON_GetObjectItem(item, "l");
        cJSON *c  = cJSON_GetObjectItem(item, "c");
        cJSON *v  = cJSON_GetObjectItem(item, "v");
        cJSON *a  = cJSON_GetObjectItem(item, "a");
        cJSON *pc = cJSON_GetObjectItem(item, "pc");

        if (!c) continue;
        if (!t || !t->valuestring || strncmp(t->valuestring, latest_day, 10) != 0) {
            skipped_old_days++;
            continue;
        }

        stock_timeline_point_t *pt = &out_pts[count];
        memset(pt, 0, sizeof(*pt));

        if (t && t->valuestring)
            snprintf(pt->time, sizeof(pt->time), "%s", t->valuestring);
        else if (t)
            snprintf(pt->time, sizeof(pt->time), "%d", (int)t->valuedouble);

        pt->price     = (float)c->valuedouble;
        pt->open      = o  ? (float)o->valuedouble  : pt->price;
        pt->high      = h  ? (float)h->valuedouble  : pt->price;
        pt->low       = l  ? (float)l->valuedouble  : pt->price;
        pt->volume    = v  ? (float)v->valuedouble  : 0.0f;
        pt->amount    = a  ? (float)a->valuedouble  : 0.0f;
        pt->pre_close = pc ? (float)pc->valuedouble : 0.0f;
        cum_volume += pt->volume;
        cum_amount += pt->amount;
        if (cum_volume > 0.001f && cum_amount > 0.001f) {
            /* 📊 Mairui 的 v 单位是“手”，成交额是“元”，均价需除以 100 股 */
            pt->avg = cum_amount / (cum_volume * 100.0f);
        } else {
            pt->avg = pt->price;
        }
        if (pre_close > 0.001f) {
            pt->pre_close = pre_close;
        }

        count++;
    }

    cJSON_Delete(json);
    ESP_LOGI(TAG, "📊 分时 %s: %s %d 点(丢弃旧交易日 %d 条)",
             code, latest_day, count, skipped_old_days);
    return count;
}

int stock_api_get_timeline(const char *code, float pre_close,
                            stock_timeline_point_t *out_pts, int max_pts) {
    api_lock();
    int ret = stock_api_get_timeline_locked(code, pre_close, out_pts, max_pts);
    api_unlock();
    return ret;
}
