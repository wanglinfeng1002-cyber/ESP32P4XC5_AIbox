#include "gx610_dock.h"

enum {
    ICON_SIZE = 100,
    APP_COUNT = 8,
    VOLUME = APP_COUNT,
    BACKLIGHT,
    ICON_COUNT,
    MIN_BACKLIGHT = 20,
};

static const uint32_t accents[ICON_COUNT] = {
    0x65b7ff, 0x61d8a0, 0xff8f67, 0x6db8ff,
    0x38ceff, 0xffae53, 0xbf89ff, 0xff756f, 0x8ddcff, 0xffcf82,
};

static lv_image_dsc_t icon_sources[ICON_COUNT];
static lv_obj_t *apps;
static lv_obj_t *adjustment;
static lv_obj_t *slider;
static lv_obj_t *readout;
static lv_obj_t *indicators[2];
static gx610_backlight_cb_t apply_backlight;
static uint8_t backlight_level = 100;
static uint8_t volume_level = 62;
static int active_control = -1;

static lv_obj_t *flat_object(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return obj;
}

static void show_value(void)
{
    int value = active_control == BACKLIGHT ? backlight_level : volume_level;
    lv_label_set_text_fmt(readout, "%d%%", value);
}

static void set_value(lv_event_t *event)
{
    lv_obj_t *control = lv_event_get_target_obj(event);
    if (active_control < 0) {
        return;
    }
    if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED) {
        if (active_control == BACKLIGHT) {
            lv_slider_set_value(control, backlight_level, LV_ANIM_OFF);
        }
        return;
    }

    const uint8_t value = lv_slider_get_value(control);
    if (active_control == BACKLIGHT) {
        if (value != backlight_level && apply_backlight(value)) {
            backlight_level = value;
        }
    } else {
        volume_level = value;
    }
    show_value();
}

static void show_home(lv_event_t *event)
{
    (void)event;
    active_control = -1;
    lv_obj_add_flag(indicators[0], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(indicators[1], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(adjustment, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(apps, LV_OBJ_FLAG_HIDDEN);
}

static void select_control(int index)
{
    if (active_control == index) {
        show_home(NULL);
        return;
    }

    lv_obj_add_flag(indicators[0], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(indicators[1], LV_OBJ_FLAG_HIDDEN);
    active_control = index;
    const bool light = index == BACKLIGHT;
    lv_obj_remove_flag(indicators[index - APP_COUNT], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(apps, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(adjustment, LV_OBJ_FLAG_HIDDEN);
    lv_slider_set_range(slider, light ? MIN_BACKLIGHT : 0, 100);
    lv_slider_set_value(slider, light ? backlight_level : volume_level, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(accents[index]), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(accents[index]), LV_PART_KNOB);
    show_value();
}

static void release_glass(void *object, int32_t opacity)
{
    lv_obj_set_style_bg_opa(object, (lv_opa_t)opacity, 0);
    lv_obj_set_style_border_opa(object, (lv_opa_t)LV_MIN(opacity * 3, LV_OPA_COVER), 0);
}

static void tile_event(lv_event_t *event)
{
    lv_obj_t *tile = lv_event_get_current_target_obj(event);
    lv_obj_t *glass = lv_obj_get_child(tile, 1);
    const lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        lv_anim_delete(glass, release_glass);
        release_glass(glass, LV_OPA_40);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        lv_anim_t fade;
        lv_anim_init(&fade);
        lv_anim_set_var(&fade, glass);
        lv_anim_set_values(&fade, LV_OPA_40, LV_OPA_TRANSP);
        lv_anim_set_duration(&fade, 220);
        lv_anim_set_exec_cb(&fade, release_glass);
        lv_anim_start(&fade);
    } else if (code == LV_EVENT_CLICKED) {
        int index = (int)(uintptr_t)lv_event_get_user_data(event);
        if (index >= APP_COUNT) {
            select_control(index);
        }
    }
}

static void create_tile(lv_obj_t *parent, int index, int x, const uint8_t *icons)
{
    const lv_color_t accent = lv_color_hex(accents[index]);
    lv_obj_t *tile = flat_object(parent);
    lv_obj_set_size(tile, 112, 116);
    lv_obj_set_pos(tile, x, 8);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tile, tile_event, LV_EVENT_ALL, (void *)(uintptr_t)index);

    icon_sources[index] = (lv_image_dsc_t) {
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC,
            .cf = LV_COLOR_FORMAT_RGB565,
            .w = ICON_SIZE, .h = ICON_SIZE, .stride = ICON_SIZE * 2,
        },
        .data_size = ICON_SIZE * ICON_SIZE * 2,
        .data = icons + index * ICON_SIZE * ICON_SIZE * 2,
    };
    lv_obj_t *image = lv_image_create(tile);
    lv_image_set_src(image, &icon_sources[index]);
    lv_obj_set_style_radius(image, 21, 0);
    lv_obj_center(image);

    // 高光独立于位图，按压时出现，松手后短暂衰减。
    lv_obj_t *glass = flat_object(tile);
    lv_obj_set_size(glass, 100, 100);
    lv_obj_center(glass);
    lv_obj_set_style_radius(glass, 21, 0);
    lv_obj_set_style_bg_color(glass, accent, 0);
    lv_obj_set_style_border_width(glass, 2, 0);
    lv_obj_set_style_border_color(glass, accent, 0);
    release_glass(glass, LV_OPA_TRANSP);

    if (index >= APP_COUNT) {
        lv_obj_t *dot = flat_object(tile);
        lv_obj_set_size(dot, 26, 3);
        lv_obj_align(dot, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, accent, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);
        indicators[index - APP_COUNT] = dot;
    }
}

void gx610_dock_show(lv_display_t *display, const uint8_t *icons,
                     gx610_backlight_cb_t set_backlight)
{
    apply_backlight = set_backlight;
    lv_obj_t *screen = lv_display_get_screen_active(display);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x101318), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

    lv_obj_t *rail = flat_object(screen);
    lv_obj_set_size(rail, 1888, 132);
    lv_obj_center(rail);
    lv_obj_set_style_radius(rail, 23, 0);
    lv_obj_set_style_bg_color(rail, lv_color_hex(0x20262d), 0);
    lv_obj_set_style_bg_grad_color(rail, lv_color_hex(0x13171c), 0);
    lv_obj_set_style_bg_grad_dir(rail, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(rail, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(rail, 1, 0);
    lv_obj_set_style_border_color(rail, lv_color_hex(0x50565d), 0);

    apps = flat_object(rail);
    lv_obj_set_size(apps, 1450, 130);
    for (int i = 0; i < APP_COUNT; i++) {
        create_tile(apps, i, 55 + (i % 4) * 163 + (i / 4) * 733, icons);
    }

    for (int i = 0; i < 2; i++) {
        lv_obj_t *divider = flat_object(i == 0 ? apps : rail);
        lv_obj_set_size(divider, 1, 64);
        lv_obj_set_pos(divider, i == 0 ? 695 : 1480, 33);
        lv_obj_set_style_bg_color(divider, lv_color_hex(0x515962), 0);
        lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    }
    create_tile(rail, VOLUME, 1540, icons);
    create_tile(rail, BACKLIGHT, 1710, icons);

    adjustment = flat_object(rail);
    lv_obj_set_size(adjustment, 1450, 130);
    lv_obj_add_flag(adjustment, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *home = flat_object(adjustment);
    lv_obj_set_size(home, 106, 88);
    lv_obj_align(home, LV_ALIGN_LEFT_MID, 38, 0);
    lv_obj_set_style_radius(home, 20, 0);
    lv_obj_set_style_bg_color(home, lv_color_hex(0x232b34), 0);
    lv_obj_set_style_bg_color(home, lv_color_hex(0x3e6278), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(home, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(home, 1, 0);
    lv_obj_set_style_border_color(home, lv_color_hex(0x627687), 0);
    lv_obj_add_flag(home, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(home, show_home, LV_EVENT_CLICKED, NULL);
    lv_obj_t *home_label = lv_label_create(home);
    lv_label_set_text(home_label, LV_SYMBOL_LEFT " " LV_SYMBOL_HOME);
    lv_obj_set_style_text_color(home_label, lv_color_hex(0xf2f5f8), 0);
    lv_obj_set_style_text_font(home_label, &lv_font_montserrat_26, 0);
    lv_obj_center(home_label);

    slider = lv_slider_create(adjustment);
    lv_obj_set_size(slider, 1090, 36);
    lv_obj_align(slider, LV_ALIGN_LEFT_MID, 170, 0);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x414a53), 0);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(slider, 0, 0);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(slider, 6, LV_PART_KNOB);
    lv_obj_set_style_border_width(slider, 2, LV_PART_KNOB);
    lv_obj_set_style_border_color(slider, lv_color_hex(0xe2e9ee), LV_PART_KNOB);
    lv_obj_set_ext_click_area(slider, 23);
    lv_obj_add_event_cb(slider, set_value, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(slider, set_value, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(slider, set_value, LV_EVENT_PRESS_LOST, NULL);

    readout = lv_label_create(adjustment);
    lv_obj_set_style_text_color(readout, lv_color_hex(0xf2f5f8), 0);
    lv_obj_set_style_text_font(readout, &lv_font_montserrat_26, 0);
    lv_obj_align(readout, LV_ALIGN_RIGHT_MID, -57, 0);
}
