# -*- coding: utf-8 -*-
set(CODEX_SOUND_ASSETS
    "${CMAKE_CURRENT_LIST_DIR}/../assets/sounds/popup.ogg"
    "${CMAKE_CURRENT_LIST_DIR}/../assets/sounds/success.ogg"
    "${CMAKE_CURRENT_LIST_DIR}/../assets/sounds/exclamation.ogg"
    "${CMAKE_CURRENT_LIST_DIR}/../assets/sounds/vibration.ogg"
    "${CMAKE_CURRENT_LIST_DIR}/../assets/sounds/low_battery.ogg"
)

idf_component_register(
    SRCS
        "axs15260_lcd.c"
        "codex_link.c"
        "codex_ogg_demuxer.cpp"
        "codex_sound.cpp"
        "main.c"
        "boards/sila-p4c5/pmu_axp2101.cc"
    EMBED_FILES ${CODEX_SOUND_ASSETS}
    INCLUDE_DIRS "." "boards/sila-p4c5"
    REQUIRES
        codex_pet
        driver
        esp_app_format
        esp_driver_i2c
        esp_driver_i2s
        fatfs
        esp_hw_support
        esp_lcd
        esp_lcd_axs15260
        esp_timer
        espressif__esp_audio_codec
        espressif__esp_codec_dev
        espressif__esp_tinyusb
        json
        lvgl
        esp_lvgl_port
        wear_levelling
        XPowersLib
)

# 只把按 Mac/Windows 分类的 USB 工具盘文件打进 assets FAT 分区，不包含 Codex 宠物源素材。
# FLASH_IN_PROJECT 让 idf.py flash 自动把驱动盘镜像烧录到 0x810000。
fatfs_create_spiflash_image(assets "${PROJECT_DIR}/usb_driver_disk" FLASH_IN_PROJECT)
