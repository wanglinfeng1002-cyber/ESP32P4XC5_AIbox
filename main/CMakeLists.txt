# -*- coding: utf-8 -*-
# 🚀 6.2 寸桌搭固件 main 组件
#   - 面板层沿用本工程的多屏描述表（panel_sources.cmake）
#   - 应用层从范例工程 esp32p4_6.2in_axs15260d 移植（app/ui/games/features/services）

include("${CMAKE_CURRENT_LIST_DIR}/cmake/panel_sources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/app_sources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/ui_sources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/game_sources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/feature_sources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/service_sources.cmake")

idf_component_register(SRCS ${PANEL_SRCS}
                            ${APP_SRCS}
                            ${UI_SRCS}
                            ${GAME_SRCS}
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
                             esp_driver_i2s esp_driver_i2c esp_driver_jpeg usb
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
#    保留是为了应用代码能原样回流到范例工程的 LVGL8 分支。
target_compile_options(${COMPONENT_LIB} PRIVATE
    -include "${CMAKE_CURRENT_LIST_DIR}/lvgl8_compat.h")

# 🔌 USB 副屏：TinyUSB 需要工程自带的描述符和配置头
idf_build_get_property(build_components BUILD_COMPONENTS)
if(tinyusb IN_LIST build_components)
    set(tinyusb_name tinyusb)
else()
    set(tinyusb_name espressif__tinyusb)
endif()

idf_component_get_property(tusb_lib ${tinyusb_name} COMPONENT_LIB)
target_include_directories(${tusb_lib} PUBLIC "${CMAKE_CURRENT_LIST_DIR}/tusb")
target_sources(${tusb_lib} PUBLIC "${CMAKE_CURRENT_LIST_DIR}/tusb/usb_descriptors.c")

if(AI_CHAT_AUTOTEST_ON_BOOT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE AI_CHAT_AUTOTEST_ON_BOOT=1)
endif()
