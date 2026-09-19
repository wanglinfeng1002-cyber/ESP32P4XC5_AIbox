idf_component_register(
    SRCS "sd_scanner.c" "main.c" "c5_sdio_flasher.c" "sc7a20.c" "pmu_axp2101.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_wifi esp_wifi_remote esp_hosted esp-serial-flasher
                  nvs_flash esp_netif esp_event esp_driver_gpio esp_driver_sdmmc sdmmc fatfs esp_driver_i2c XPowersLib
    EMBED_FILES "c5_firmware/bootloader.bin"
                "c5_firmware/partition_table.bin"
                "c5_firmware/ota_data_initial.bin"
                "c5_firmware/network_adapter.bin"
)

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
