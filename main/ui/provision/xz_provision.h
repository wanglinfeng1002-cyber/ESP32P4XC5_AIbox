// -*- coding: utf-8 -*-
#pragma once
#include "wifi_scanner.h"
typedef void (*xz_provision_request_cb_t)(const char *ssid, const char *password);
typedef void (*xz_provision_close_cb_t)(void);
// ssid 为 NULL 表示扫描请求；回调负责把操作交给工作任务。
void xz_provision_set_request_cb(xz_provision_request_cb_t cb);
void xz_provision_set_close_cb(xz_provision_close_cb_t cb);
void xz_provision_open(void);
void xz_provision_close(void);
void xz_provision_update(wifi_scanner_event_t event, const wifi_scanner_scan_result_t *scan);
