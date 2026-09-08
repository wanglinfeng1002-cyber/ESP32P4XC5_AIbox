# -*- coding: utf-8 -*-
# 📦 功能页源码
set(FEATURE_SRCS
    "features/ai_chat/ai_chat_page.c"
    "features/ai_chat/xiaozhi_audio_engine.cc"
    "features/ai_chat/xiaozhi_chat_component.cc"
    "features/ai_chat/xiaozhi_mqtt_protocol.cc"
    "features/ai_chat/xiaozhi_ota_client.cc"
    "features/ai_chat/xiaozhi_settings.cc"
    "features/ai_chat/xiaozhi_system.cc"
    "features/audio_spectrum/audio_spectrum_page.cc"
    "features/secondary_display/usb_device_app.c"
    "features/secondary_display/usb_display.c"
    "features/secondary_display/usb_frame.c")

list(APPEND APP_INCLUDE_DIRS
    "features/ai_chat"
    "features/audio_spectrum"
    "features/secondary_display")
