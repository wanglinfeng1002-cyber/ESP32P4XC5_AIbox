// -*- coding: utf-8 -*-
#pragma once

#include "esp_err.h"
#include "stock_types.h"

esp_err_t stock_store_save(const char codes[][20], const stock_info_t *stocks,
                           int count, int max_stocks);
esp_err_t stock_store_load(char codes[][20], stock_info_t *stocks,
                           int *out_count, int max_stocks);
