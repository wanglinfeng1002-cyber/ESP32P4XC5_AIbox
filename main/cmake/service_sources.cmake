# -*- coding: utf-8 -*-
# 🔧 服务与驱动源码
set(SERVICE_SRCS
    "services/wifi/wifi_scanner.c"
    "services/storage/wifi_config_store.c"
    "services/weather/weather_service.c"
    "services/time/sntp_helper.c")

set(DRIVER_SRCS
    "drivers/storage/sd_scanner.c")

list(APPEND APP_INCLUDE_DIRS
    "services/wifi"
    "services/storage"
    "services/weather"
    "services/time"
    "drivers/storage")
