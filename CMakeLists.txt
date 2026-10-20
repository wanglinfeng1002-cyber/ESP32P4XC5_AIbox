cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(p4_mipi_lcd)

# LVGL 的 FreeRTOS 适配会包含 atomic.h，其中部分静态内联接口不会在该源文件中使用。
# 仅对第三方 LVGL 组件关闭此警告，保留工程自身的未使用函数检查。
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_compile_options(${lvgl_lib} PRIVATE -Wno-unused-function)
