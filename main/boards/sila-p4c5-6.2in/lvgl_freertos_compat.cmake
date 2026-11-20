# LVGL 9.5.0 的通用 FreeRTOS 适配把字节数转换成栈元素数，
# ESP-IDF 的 xTaskCreate 却直接接收字节数；同时将纯软件绘制线程栈放入 PSRAM 节省 16KB 内部 SRAM。
# 只替换构建副本，保留组件原文件。
idf_component_get_property(xl_lvgl_dir lvgl__lvgl COMPONENT_DIR)
idf_component_get_property(xl_lvgl_target lvgl__lvgl COMPONENT_LIB)
set(xl_lvgl_rtos_source "${xl_lvgl_dir}/src/osal/lv_freertos.c")
file(READ "${xl_lvgl_rtos_source}" xl_lvgl_rtos_content)
set(xl_stack_conversion "(configSTACK_DEPTH_TYPE)(usStackSize / sizeof(StackType_t))")
string(FIND "${xl_lvgl_rtos_content}" "${xl_stack_conversion}" xl_stack_conversion_pos)
if(xl_stack_conversion_pos EQUAL -1)
    message(FATAL_ERROR "LVGL 任务栈实现已变化，请重新核对 ESP-IDF 字节单位适配")
endif()
string(REPLACE "${xl_stack_conversion}" "(configSTACK_DEPTH_TYPE)usStackSize"
       xl_lvgl_rtos_content "${xl_lvgl_rtos_content}")
if(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY)
    set(xl_lvgl_rtos_content "#include \"esp_heap_caps.h\"\n${xl_lvgl_rtos_content}")
    string(REPLACE "xTaskCreate(" "xTaskCreateWithCaps("
           xl_lvgl_rtos_content "${xl_lvgl_rtos_content}")
    string(REPLACE "&pxThread->xTaskHandle);" "&pxThread->xTaskHandle, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);"
           xl_lvgl_rtos_content "${xl_lvgl_rtos_content}")
    string(REPLACE "vTaskDelete(pxThread->xTaskHandle);" "vTaskDeleteWithCaps(pxThread->xTaskHandle);"
           xl_lvgl_rtos_content "${xl_lvgl_rtos_content}")
endif()
set(xl_lvgl_rtos_copy "${CMAKE_CURRENT_BINARY_DIR}/lv_freertos_idf.c")
file(CONFIGURE OUTPUT "${xl_lvgl_rtos_copy}" CONTENT "${xl_lvgl_rtos_content}" @ONLY)
get_target_property(xl_lvgl_sources ${xl_lvgl_target} SOURCES)
list(REMOVE_ITEM xl_lvgl_sources "${xl_lvgl_rtos_source}")
list(APPEND xl_lvgl_sources "${xl_lvgl_rtos_copy}")
set_property(TARGET ${xl_lvgl_target} PROPERTY SOURCES "${xl_lvgl_sources}")
target_include_directories(${xl_lvgl_target} PRIVATE "${xl_lvgl_dir}/src/osal")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${xl_lvgl_rtos_source}")
