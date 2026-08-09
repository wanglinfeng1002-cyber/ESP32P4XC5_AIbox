/* SPDX-License-Identifier: Apache-2.0
 * Codex 数据链路: USB CDC-ACM JSONL 协议 (v1).
 *
 * 每行一个完整 JSON, 顶层可携带 "v":<int> 协议版本号 (当前 = 1).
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
 *                        primary_reset, secondary_reset }
 *   任意事件可在顶层附带 total_tokens 字段, 板端会顺便刷一次用量.
 *
 *   伪打字机增量帧 (PC 端把完整 agent_message 拆成 N 帧, 只更新气泡):
 *     bubble           { type, role, text }
 *                      role = "agent"|"thinking"|"user"|"system" 决定文字颜色;
 *                      text 一般是累积截尾文本 (约 100 字符).
 *                      不创建消息卡, 不切宠物状态, 不刷用量.
 *
 *   宠物形象 (设备端本地内置):
 *     pet_avatar       { type, avatar }
 *                       avatar = "codex|dewey|fireball|rocky|seedy|stacky|bsod|null-signal"
 *
 * == 板 -> PC ==
 *     hello            { type, v, fw_ver, name }     // DTR/RTS 翻起时主动发
 *     version_mismatch { type, v, board_v, pc_v }    // 收到的事件 v 与本机不一致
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
    lv_obj_t *primary_quota_bar;
    lv_obj_t *primary_quota_label;
    lv_obj_t *primary_reset_label;
    lv_obj_t *secondary_quota_bar;
    lv_obj_t *secondary_quota_label;
    lv_obj_t *secondary_reset_label;
} codex_link_ui_t;

/* 横竖屏重建 UI 后刷新目标对象, 避免 USB 事件写到旧控件. */
void codex_link_update_ui(const codex_link_ui_t *ui);

/* 启动 USB CDC + RX 任务. 收到事件后会在 LVGL 上下文更新整组 UI. */
void codex_link_start(const codex_link_ui_t *ui);

#ifdef __cplusplus
}
#endif
