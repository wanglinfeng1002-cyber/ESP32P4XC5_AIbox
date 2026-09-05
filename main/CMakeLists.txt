set(srcs
    "axs15260_lcd.c"
    "jd9365tx_lcd.c"
    "jd9365tx_touch.c"
    "app_video.c"
    "main.c"
    "boards/sila-p4c5/pmu_axp2101.cc"
)

set(include_dirs "." "boards/sila-p4c5")

# 注意：组件依赖在 sdkconfig 载入前的"早期展开"阶段确定，不能用 CONFIG_* 条件包含，
# 否则 usb / esp_driver_jpeg / tinyusb 不会进入依赖图。故此处无条件声明。
set(priv_requires
    esp_lcd esp_lcd_axs15260 esp_hw_support esp_psram esp_driver_gpio esp_driver_i2c
    esp_video esp_timer esp_system XPowersLib esp_driver_ppa esp_mm
    esp_driver_jpeg usb espressif__tinyusb fatfs wear_levelling
)

# USB 副屏源码可按模式条件编译（SRCS 在 sdkconfig 之后的第二阶段展开，允许 CONFIG_*）
if(CONFIG_APP_USB_SCREEN_MODE)
    list(APPEND srcs
        "usb_screen/usb_screen.c"
        "usb_screen/app_usb.c"
        "usb_screen/app_vendor.c"
        "usb_screen/app_lcd.c"
        "usb_screen/app_hid.c"
        "usb_screen/app_touch.c"
        "usb_screen/app_assets.c"
        "usb_screen/app_msc.c"
        "usb_screen/usb_frame.c"
        "usb_screen/frame_stream.c"
        "usb_screen/jpeg_frame.c"
    )
    list(APPEND include_dirs "usb_screen" "usb_screen/tusb")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS ${include_dirs}
    PRIV_REQUIRES ${priv_requires}
)

# 把本工程的 tusb_config.h 与描述符无条件注入 tinyusb 组件（参考官方 usb_extend_screen 示例）。
# tinyusb 一旦被引入就始终需要 tusb_config.h，因此这里不加 CONFIG_ 条件。
idf_build_get_property(build_components BUILD_COMPONENTS)
if(tinyusb IN_LIST build_components)
    set(tinyusb_name tinyusb)            # 本地组件
else()
    set(tinyusb_name espressif__tinyusb) # 托管组件
endif()

idf_component_get_property(tusb_lib ${tinyusb_name} COMPONENT_LIB)
target_include_directories(${tusb_lib} PUBLIC "${CMAKE_CURRENT_LIST_DIR}/usb_screen/tusb")
target_sources(${tusb_lib} PUBLIC "${CMAKE_CURRENT_LIST_DIR}/usb_screen/tusb/usb_descriptors.c")

cmake_policy(SET CMP0079 NEW)
target_link_libraries(${tusb_lib} PRIVATE ${COMPONENT_LIB})

# assets 分区镜像：把 Windows 驱动安装包等文件打进 FAT（wear levelling）镜像，
# 随 idf.py flash 一并烧录，PC 侧经 MSC 以 U 盘形式访问。
fatfs_create_spiflash_image(assets "${PROJECT_DIR}/assets" FLASH_IN_PROJECT)
