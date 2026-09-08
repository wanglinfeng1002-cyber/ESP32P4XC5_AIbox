// -*- coding: utf-8 -*-
#include "app_page_catalog.h"

static const app_page_descriptor_t s_pages[APP_PAGE_MAX] = {
    [APP_PAGE_HOME] = {APP_PAGE_HOME, "home", "主页", "主页",
                       APP_IMAGE_WEATHER, false},
    [APP_PAGE_PROVISION] = {APP_PAGE_PROVISION, "provision", "配网",
                            "设置", APP_IMAGE_SETTINGS, true},
    [APP_PAGE_FLIP_CLOCK] = {APP_PAGE_FLIP_CLOCK, "flip_clock",
                             "时钟天气", "时钟天气", APP_IMAGE_WEATHER, true},
    [APP_PAGE_STOCK] = {APP_PAGE_STOCK, "stock", "股票", "股票",
                        APP_IMAGE_CHART, true},
    [APP_PAGE_GAME] = {APP_PAGE_GAME, "game", "游戏", "游戏",
                       APP_IMAGE_GAME, true},
    [APP_PAGE_AI_CHAT] = {APP_PAGE_AI_CHAT, "ai_chat", "AI聊天",
                          "AI聊天", APP_IMAGE_MESSAGE, true},
    [APP_PAGE_AUDIO_SPECTRUM] = {APP_PAGE_AUDIO_SPECTRUM, "audio_spectrum",
                                 "音乐频谱", "音乐频谱", APP_IMAGE_MUSIC, true},
    [APP_PAGE_SECONDARY_DISPLAY] = {APP_PAGE_SECONDARY_DISPLAY,
                                    "secondary_display", "USB副屏",
                                    "副屏", APP_IMAGE_DEVICE, true},
};

static const app_page_t s_home_nav_pages[] = {
    APP_PAGE_SECONDARY_DISPLAY, APP_PAGE_AUDIO_SPECTRUM, APP_PAGE_AI_CHAT,
    APP_PAGE_FLIP_CLOCK,        APP_PAGE_STOCK,          APP_PAGE_GAME,
    APP_PAGE_PROVISION,
};

static bool is_valid_page(app_page_t page) {
  return page >= 0 && page < APP_PAGE_MAX;
}

const app_page_descriptor_t *app_page_catalog_get(app_page_t page) {
  if (!is_valid_page(page)) {
    return NULL;
  }
  return &s_pages[page];
}

const char *app_page_catalog_name(app_page_t page) {
  const app_page_descriptor_t *desc = app_page_catalog_get(page);
  return (desc && desc->name) ? desc->name : "unknown";
}

const char *app_page_catalog_title(app_page_t page) {
  const app_page_descriptor_t *desc = app_page_catalog_get(page);
  return (desc && desc->title) ? desc->title : "未知页面";
}

size_t app_page_catalog_home_nav_count(void) {
  return sizeof(s_home_nav_pages) / sizeof(s_home_nav_pages[0]);
}

const app_page_descriptor_t *app_page_catalog_home_nav_get(size_t index) {
  if (index >= app_page_catalog_home_nav_count()) {
    return NULL;
  }
  const app_page_descriptor_t *desc =
      app_page_catalog_get(s_home_nav_pages[index]);
  if (!desc || !desc->show_on_home) {
    return NULL;
  }
  return desc;
}
