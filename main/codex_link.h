/* SPDX-License-Identifier: Apache-2.0
 * Codex 数据链路: USB CDC-ACM JSONL 协议 (v5).
 *
 * 每行一个完整 JSON, 顶层可携带 "v":<int> 协议版本号 (当前 = 5).
 * 板端与 PC 双向通信, 字符集 UTF-8, 换行符 '\n' 或 '\r' 都视为帧边界.
 *
 * == PC -> 板 ==
 *   对话事件 (会创建消息卡 + 切换宠物状态 + 更新气泡):
 *     user_message     { type, text, time, project, project_icon, project_color }
 *     agent_message    { type, text, time, project, project_icon, project_color }
 *     reasoning        { type, text, time, project*, ... }
 *     function_call    { type, text, time, project*, ... }
 *     tool_result      { type, text, time, project*, ... }
 *     task_started     { type, time, project*, ... }
 *     task_complete    { type, time, project*, ... }
 *     failed           { type, text, time, project*, ... }
 *
 *   用量同步 (只更新左下 Token 卡, 不动状态):
 *     token_count      { type, total_tokens, primary_percent, secondary_percent,
 *                        primary_reset, secondary_reset, plan }
 *   一周额度优先取 secondary，secondary 未知时回退到 primary。
 *   Plus 等含 5 小时短窗口的套餐: primary=5小时, secondary=1周,
 *   两者同时有效时额度卡显示 5 小时格; 否则 5 小时格保持隐藏。
 *   plan 为订阅类型 (plus/pro/prolite/...), 空串或缺失时徽章不更新。
 *   任意事件可在顶层附带 total_tokens 字段, 板端会顺便刷一次用量.
 *
 *   伪打字机增量帧 (PC 端把完整 agent_message 拆成 N 帧, 只更新气泡):
 *     bubble           { type, role, text }
 *                      role = "agent"|"thinking"|"user"|"system" 决定文字颜色;
 *                      text 一般是累积截尾文本 (约 100 字符).
 *                      不创建消息卡, 不切宠物状态, 不刷用量.
 *
 *   会话状态 (只更新左下额度卡顶行, 不动状态/不进消息中心):
 *     session_status   { type, model, effort, tps_tenths, fast, config_effort }
 *                       model         = 当前会话模型名, 例如 "gpt-5.6-sol";
 *                       effort        = 当前 turn 的推理强度 (turn_context);
 *                       tps_tenths    = 输出 token/秒 ×10 (保留, 屏幕不再显示);
 *                       fast          = config.toml service_tier 是否为 priority
 *                                       (Desktop 的"倍速"开关), 缺失时不动;
 *                       config_effort = config.toml 里的默认强度, 与 effort
 *                                       不同时标签显示 "高→中"。
 *
 *   推理强度切换应答 (板端点击强度标签后, 上位机写完 config.toml 回复):
 *     effort_set       { type, ok, effort, desktop, error }
 *                       ok=true 时板端把标签定格为 effort; 失败则回退并提示。
 *                       ok 以 Desktop 选择器是否真的改变为准 (desktop=true);
 *                       Desktop 没运行时只写 config 也算 ok, 此时 desktop=false。
 *                       板端 15 秒未收到应答会自动回退待定态。
 *   倍速切换应答:
 *     fast_set         { type, ok, on, error }
 *   听写(语音对话)应答: 板端点 logo 后上位机点 Desktop 的"听写"/"转录并发送"
 *     dictation_set    { type, ok, on, error }   on=true 正在听写
 *
 *   宠物形象 (设备端本地内置):
 *     pet_avatar       { type, avatar }
 *                       avatar = "codex|dewey|fireball|rocky|seedy|stacky|bsod|null-signal"
 *
 *   握手补救:
 *     hello            { type }   // 上位机没等到 hello 时显式索要一次, 板端原样重发 hello
 *
 * == 板 -> PC ==
 *     hello            { type, v, fw_ver, name, boot_id, ... }
 *                      DTR/RTS 翻起时主动发; boot_id 每次上电随机生成,
 *                      上位机据此区分"设备真的重启了"和"只是重新打开串口",
 *                      只有 boot_id 变化才需要补发历史消息。
 *     version_mismatch { type, v, board_v, pc_v }    // 收到的事件 v 与本机不一致
 *     set_effort       { type, effort }              // 用户点击强度标签, 请求切换
 *     set_fast         { type, on }                  // 用户点击倍速标签, 请求开关
 *     set_dictation    { type, action }              // 用户点 logo: toggle = 空闲则开始听写, 听写中则转录并发送
 *
 * 板端接收行上限 LINE_BUF_SIZE (32768), 超过会丢整行并打 warning.
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    lv_obj_t *pet;
    lv_obj_t *feed;
    lv_obj_t *bubble;
    lv_obj_t *token_total_label;
    lv_obj_t *weekly_quota_bar;
    lv_obj_t *weekly_quota_label;
    lv_obj_t *weekly_reset_label;
    lv_obj_t *five_quota_cell;    /* 短窗口行容器, 无双窗口数据时隐藏 */
    lv_obj_t *five_caption_label; /* 短窗口行标题, 按 primary_window_minutes 命名 */
    lv_obj_t *five_quota_bar;
    lv_obj_t *five_quota_label;
    lv_obj_t *five_reset_label;
    lv_obj_t *plan_label;         /* 标题旁订阅徽章, 收到 plan 前隐藏 */
    lv_obj_t *session_model_label;
    lv_obj_t *session_effort_label;
    lv_obj_t *fast_icon;          /* 倍速闪电图标 (lv_image), 可点击, recolor 表示状态 */
    lv_obj_t *logo_icon;          /* 左上角 logo (lv_image), 听写中红色呼吸 */
    /* 短窗口行显示/隐藏时切换额度卡紧凑档并让宠物避让, 由 main.c 实现。 */
    void (*set_dual_quota)(bool dual);
} codex_link_ui_t;

/* 横竖屏重建 UI 后刷新目标对象, 避免 USB 事件写到旧控件. */
void codex_link_update_ui(const codex_link_ui_t *ui);

/* 启动 USB CDC + 驱动 U 盘 + RX 任务. 收到事件后会在 LVGL 上下文更新整组 UI. */
void codex_link_start(const codex_link_ui_t *ui);

/* 触摸强度标签: 按 低→中→高→极高 循环向上位机发 set_effort, 标签先显示
 * 待定态, 收到 effort_set 应答后定格. 必须在 LVGL 上下文调用. */
void codex_link_cycle_effort(void);

/* 触摸倍速标签: 向上位机发 set_fast 切换 service_tier, 收到应答后定格. */
void codex_link_toggle_fast(void);

/* 触摸左上角 logo: 空闲时让 Desktop 开始听写, 听写中则转录并发送. */
void codex_link_toggle_dictation(void);

#ifdef __cplusplus
}
#endif
