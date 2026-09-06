# Codex 像素宠物 + 对话气泡组件
set(GENERATED_SRCS
    "src/generated/codex_pet_assets_codex.c"
    "src/generated/codex_pet_assets_dewey.c"
    "src/generated/codex_pet_assets_fireball.c"
    "src/generated/codex_pet_assets_rocky.c"
    "src/generated/codex_pet_assets_seedy.c"
    "src/generated/codex_pet_assets_stacky.c"
    "src/generated/codex_pet_assets_bsod.c"
    "src/generated/codex_pet_assets_null_signal.c"
    "src/generated/chatgpt_logo.c"
    "src/generated/codex_sound_icons.c"
    "src/generated/codex_zap_icon.c"
)

idf_component_register(
    SRCS
        "src/codex_pet.c"
        "src/codex_pet_storage.c"
        "src/codex_bubble.c"
        "src/codex_feed.c"
        "src/codex_quota_bar.c"
        "src/fonts/font_dingtalk_20.c"
        "src/fonts/font_dingtalk_40.c"
        ${GENERATED_SRCS}
    INCLUDE_DIRS "include"
    REQUIRES lvgl__lvgl esp_timer esp_partition esp_rom
)
