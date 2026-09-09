# -*- coding: utf-8 -*-
# 📦 小智核心：协议 / 音频 / MQTT / OTA / 设置 / 系统
set(FEATURE_SRCS
    "features/ai_chat/xiaozhi_audio_engine.cc"
    "features/ai_chat/xiaozhi_chat_component.cc"
    "features/ai_chat/xiaozhi_mqtt_protocol.cc"
    "features/ai_chat/xiaozhi_ota_client.cc"
    "features/ai_chat/xiaozhi_settings.cc"
    "features/ai_chat/xiaozhi_system.cc")

list(APPEND APP_INCLUDE_DIRS "features/ai_chat")
