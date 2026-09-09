# -*- coding: utf-8 -*-
# 🚀 6.2 寸小智固件 main 组件
#   - 面板层沿用本工程的多屏描述表（panel_sources.cmake）
#   - 应用层对齐杰理 AC7923AF_XiaoZhi_AXS15260D_6_2in 的形态：
#     一块常驻主屏（状态栏 + 表情 + 聊天气泡）+ 待机翻页时钟层，无页面切换框架

include("${CMAKE_CURRENT_LIST_DIR}/cmake/panel_sources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/app_sources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/ui_sources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/feature_sources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/service_sources.cmake")

idf_component_register(SRCS ${PANEL_SRCS}
                            ${APP_SRCS}
                            ${UI_SRCS}
                            ${FEATURE_SRCS}
                            ${SERVICE_SRCS}
                            ${DRIVER_SRCS}
                    INCLUDE_DIRS ${APP_INCLUDE_DIRS}
                    REQUIRES ${PANEL_REQUIRES}
                             esp_timer driver nvs_flash
                             lvgl esp_lvgl_port
                             esp_wifi esp_event esp_netif esp_hosted
                             mqtt esp_http_client json esp-tls mbedtls lwip
                             fatfs sdmmc spi_flash spiffs app_update esp_app_format
                             esp_driver_i2s esp_driver_i2c
                             espressif__esp_audio_codec espressif__esp_audio_effects
                             espressif__esp_codec_dev espressif__esp-sr espressif__esp-dsp)

# 💾 字体素材单独放 app_assets 分区，运行时 mmap 后创建 LVGL 字体
set(APP_ASSETS_STAGE_DIR "${CMAKE_BINARY_DIR}/app_assets_src")
file(MAKE_DIRECTORY "${APP_ASSETS_STAGE_DIR}")
configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/../assets/app_font_dingtalk_20.bin"
    "${APP_ASSETS_STAGE_DIR}/app_font_dingtalk_20.bin"
    COPYONLY)

spiffs_create_partition_image(app_assets
    "${APP_ASSETS_STAGE_DIR}"
    FLASH_IN_PROJECT)

# 🔁 LVGL8 兼容层：本分支跑 LVGL 9.5，该头文件整体被 #if 关掉，等于空操作。
target_compile_options(${COMPONENT_LIB} PRIVATE
    -include "${CMAKE_CURRENT_LIST_DIR}/lvgl8_compat.h")
