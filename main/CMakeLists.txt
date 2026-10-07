set(srcs
    "sd_scanner.c"
    "main.c"
    "board_gpio_isr.c"
    "c5_sdio_flasher.c"
    "sc7a20.c"
    "pmu_axp2101.cpp"
    "axs15260_lcd.c"
    "st7701_lcd.c"
    "cst826_touch.c"
    "es8389_sound.c"
)

set(include_dirs "." "usb_screen" "usb_screen/tusb")

set(priv_requires
    esp_wifi esp_wifi_remote esp_hosted esp-serial-flasher
    nvs_flash esp_netif esp_event esp_driver_gpio esp_driver_sdmmc sdmmc fatfs esp_driver_i2c XPowersLib
    esp_lcd esp_lcd_axs15260 esp_hw_support esp_psram esp_timer esp_system esp_driver_ppa esp_mm
    esp_driver_jpeg usb espressif__tinyusb wear_levelling esp_codec_dev esp_driver_i2s
)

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
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS ${include_dirs}
    PRIV_REQUIRES ${priv_requires}
    EMBED_FILES "c5_firmware/bootloader.bin"
                "c5_firmware/partition_table.bin"
                "c5_firmware/ota_data_initial.bin"
                "c5_firmware/network_adapter.bin"
)

# 把本工程的 tusb_config.h 与描述符注入 tinyusb 组件
idf_build_get_property(build_components BUILD_COMPONENTS)
if(tinyusb IN_LIST build_components)
    set(tinyusb_name tinyusb)
else()
    set(tinyusb_name espressif__tinyusb)
endif()

idf_component_get_property(tusb_lib ${tinyusb_name} COMPONENT_LIB)
target_include_directories(${tusb_lib} PUBLIC "${CMAKE_CURRENT_LIST_DIR}/usb_screen/tusb")
target_sources(${tusb_lib} PUBLIC "${CMAKE_CURRENT_LIST_DIR}/usb_screen/tusb/usb_descriptors.c")

cmake_policy(SET CMP0079 NEW)
target_link_libraries(${tusb_lib} PRIVATE ${COMPONENT_LIB})

# assets 分区镜像（Windows 驱动安装包）
fatfs_create_spiflash_image(assets "${PROJECT_DIR}/assets" FLASH_IN_PROJECT)


# 将四段镜像的组合指纹编译进程序。任意一段更新后，NVS 标记会自动变化，
# 下一次启动会重新执行首次烧录，避免只比较版本字符串造成漏刷。
set(c5_firmware_fingerprint_input "")
foreach(c5_firmware_file
        "bootloader.bin"
        "partition_table.bin"
        "ota_data_initial.bin"
        "network_adapter.bin")
    file(SHA256
         "${CMAKE_CURRENT_LIST_DIR}/c5_firmware/${c5_firmware_file}"
         c5_firmware_file_sha256)
    string(APPEND c5_firmware_fingerprint_input "${c5_firmware_file_sha256}")
endforeach()
string(SHA256 c5_firmware_bundle_sha256 "${c5_firmware_fingerprint_input}")
string(SUBSTRING "${c5_firmware_bundle_sha256}" 0 8 c5_firmware_marker_hex)
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    "C5_FW_MARKER=0x${c5_firmware_marker_hex}u"
    "C5_FW_SHA256=\"${c5_firmware_bundle_sha256}\"")
