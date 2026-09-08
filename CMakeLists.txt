cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(p4_6_2in_desk_setup)

# LVGL 的 FreeRTOS 适配会包含 atomic.h，其中部分静态内联接口不会在该源文件中使用。
# 仅对第三方 LVGL 组件关闭此警告，保留工程自身的未使用函数检查。
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_compile_options(${lvgl_lib} PRIVATE -Wno-unused-function)

# esp_codec_dev 在 CODEC_I2C_BACKWARD_COMPATIBLE=y 时会 include <driver/i2c.h>（旧版
# I2C 驱动），但它自己的 REQUIRES 里没写 driver，于是找不到头文件。本工程必须用旧版
# I2C 驱动（触摸已占用，新旧驱动不能共存），所以在这里补上依赖而不是关掉该选项。
idf_component_get_property(codec_lib espressif__esp_codec_dev COMPONENT_LIB)
target_link_libraries(${codec_lib} PRIVATE idf::driver)

# ESP-Hosted 2.12.9 默认用构造函数在 app_main 之前初始化 SDIO 传输层，会抢在
# 我们释放 C5 的 BOOT/GPIO28 下载 Strap 之前复位 C5。移除该自动入口，改由
# app_init.c 的 app_hosted_wifi_init() 在释放 Strap 之后显式调用 esp_hosted_init()。
idf_component_get_property(esp_hosted_lib espressif__esp_hosted COMPONENT_LIB)
get_target_property(esp_hosted_sources ${esp_hosted_lib} SOURCES)
list(FILTER esp_hosted_sources EXCLUDE REGEX "port_esp_hosted_host_init\.c$")
set_property(TARGET ${esp_hosted_lib} PROPERTY SOURCES "${esp_hosted_sources}")
