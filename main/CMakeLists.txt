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
        XPowersLib
)
