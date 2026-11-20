// -*- coding: utf-8 -*-
// 6.2 寸 AXS15260D 专用显示类 + XL 桌搭界面适配层。
//
// 一、为什么不用 MipiLcdDisplay
// 它按 RGB565 + 内部 RAM 小缓冲配置，而 AXS15260 的 DPI 只吃 RGB888
// （bits_per_pixel=24），且 452x1280 的整屏缓冲必须放 PSRAM。这里沿用本板已实测
// 可用的一组参数（见 6.2in-desk-setup 分支的 axs15260_6_2in_lcd.c）：
//   RGB888 / LVGL DIRECT 整屏逻辑缓冲 / PPA 旋转 90° 写后台物理帧缓冲。
// 通过 DPI 帧完成事件确认旧缓冲退出扫描，再复用它；逻辑和物理缓冲分别分配。
//
// 二、为什么要重写 SetupUI 一系列虚函数
// 本板界面不是 xiaozhi 默认的「状态栏 + 表情 + 字幕」，而是 XL 桌搭那套
// 「翻页时钟月历首页 + 三区对话页」（main/ui/）。基类 LcdDisplay::SetupUI() 会建
// status_bar_/content_/emoji_label_ 等控件，后续 SetStatus/SetEmotion 都直接操作
// 它们；这里既然完全换了一套界面，就必须把这些入口一起接管，否则基类会对空指针下手。
#pragma once

#include "display/lcd_display.h"

class Axs15260Display : public LcdDisplay {
public:
    // width/height 传【物理】分辨率（452x1280），旋转后逻辑分辨率为 1280x452
    Axs15260Display(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t dpi_panel,
                    esp_lcd_panel_handle_t control_panel, int width, int height);

    // ── XL 界面接管的基类入口（全部在 LVGL 锁内改控件）──
    virtual void SetupUI() override;
    virtual void SetStatus(const char* status) override;
    virtual bool SetEmotion(const char* emotion) override;
    virtual void SetChatMessage(const char* role, const char* content) override;
    virtual void RemoveChatMessage(const char* role, const char* content) override;
    virtual void ClearChatMessages() override;
    virtual void ShowNotification(const char* notification, int duration_ms = 3000) override;
    virtual void ShowNotification(const std::string& notification, int duration_ms = 3000) override;
    virtual void UpdateStatusBar(bool update_all = false) override;
    virtual void SetTheme(Theme* theme) override;
    virtual void SetPreviewImage(std::unique_ptr<LvglImage> image) override;

    // 在 LVGL 任务里真正切换表情：优先播 assets 分区里的 3D 动态 GIF，
    // 取不到再退回固件内置的静态表情。由 UiTick 排队后调用。
    void ApplyEmotion(const char* name);

private:
    lv_timer_t* tick_timer_ = nullptr;
};
