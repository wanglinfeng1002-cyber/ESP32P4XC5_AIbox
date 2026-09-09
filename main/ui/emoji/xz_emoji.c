// 历史 xiaozhi-p4c5 分支 Twemoji64 的 21 种情绪映射。
#include "xz_emoji.h"
#include <string.h>
LV_IMAGE_DECLARE(emoji_1f636_64);
LV_IMAGE_DECLARE(emoji_1f642_64);
LV_IMAGE_DECLARE(emoji_1f606_64);
LV_IMAGE_DECLARE(emoji_1f602_64);
LV_IMAGE_DECLARE(emoji_1f614_64);
LV_IMAGE_DECLARE(emoji_1f620_64);
LV_IMAGE_DECLARE(emoji_1f62d_64);
LV_IMAGE_DECLARE(emoji_1f60d_64);
LV_IMAGE_DECLARE(emoji_1f633_64);
LV_IMAGE_DECLARE(emoji_1f62f_64);
LV_IMAGE_DECLARE(emoji_1f631_64);
LV_IMAGE_DECLARE(emoji_1f914_64);
LV_IMAGE_DECLARE(emoji_1f609_64);
LV_IMAGE_DECLARE(emoji_1f60e_64);
LV_IMAGE_DECLARE(emoji_1f60c_64);
LV_IMAGE_DECLARE(emoji_1f924_64);
LV_IMAGE_DECLARE(emoji_1f618_64);
LV_IMAGE_DECLARE(emoji_1f60f_64);
LV_IMAGE_DECLARE(emoji_1f634_64);
LV_IMAGE_DECLARE(emoji_1f61c_64);
LV_IMAGE_DECLARE(emoji_1f644_64);
const lv_image_dsc_t *xz_emoji_get(const char *name) {
    if (name && strcmp(name, "neutral") == 0) return &emoji_1f636_64;
    if (name && strcmp(name, "happy") == 0) return &emoji_1f642_64;
    if (name && strcmp(name, "laughing") == 0) return &emoji_1f606_64;
    if (name && strcmp(name, "funny") == 0) return &emoji_1f602_64;
    if (name && strcmp(name, "sad") == 0) return &emoji_1f614_64;
    if (name && strcmp(name, "angry") == 0) return &emoji_1f620_64;
    if (name && strcmp(name, "crying") == 0) return &emoji_1f62d_64;
    if (name && strcmp(name, "loving") == 0) return &emoji_1f60d_64;
    if (name && strcmp(name, "embarrassed") == 0) return &emoji_1f633_64;
    if (name && strcmp(name, "surprised") == 0) return &emoji_1f62f_64;
    if (name && strcmp(name, "shocked") == 0) return &emoji_1f631_64;
    if (name && strcmp(name, "thinking") == 0) return &emoji_1f914_64;
    if (name && strcmp(name, "winking") == 0) return &emoji_1f609_64;
    if (name && strcmp(name, "cool") == 0) return &emoji_1f60e_64;
    if (name && strcmp(name, "relaxed") == 0) return &emoji_1f60c_64;
    if (name && strcmp(name, "delicious") == 0) return &emoji_1f924_64;
    if (name && strcmp(name, "kissy") == 0) return &emoji_1f618_64;
    if (name && strcmp(name, "confident") == 0) return &emoji_1f60f_64;
    if (name && strcmp(name, "sleepy") == 0) return &emoji_1f634_64;
    if (name && strcmp(name, "silly") == 0) return &emoji_1f61c_64;
    if (name && strcmp(name, "confused") == 0) return &emoji_1f644_64;
    return &emoji_1f636_64;
}
