// -*- coding: utf-8 -*-
// 触摸屏配网（main/ui/provision 的叠加层）在 xiaozhi 框架下的后端。
//
// 为什么不直接调 esp_wifi 扫描：
//   未配网时框架一定处于配网 AP 模式（WifiBoard::TryWifiConnect 里没有已存 SSID 就
//   进配网），AP 自己每 10 秒扫一次并缓存结果。esp_wifi 的扫描结果是「读一次就清空」
//   的，谁的 WIFI_EVENT_SCAN_DONE 处理器先跑谁拿到；我们再起一次扫描就会和它抢，
//   两边都可能拿到空表。而 WifiConfigurationAp 实例被 WifiManager 私有持有，拿不到。
//
// 因此这里走 AP 自己的 HTTP 接口（回环到 192.168.4.1，不经过任何外部网络）：
//   GET  /scan    → 取它缓存好的 AP 列表（永远是 10 秒内的新数据，不存在竞争）
//   POST /submit  → 用它自己的连接+重试+保存逻辑校验密码（与手机网页配网完全一致）
//   POST /exit    → 退出配网模式，之后由 WifiBoard::TryWifiConnect() 正式连接
// 好处是不改 managed_components（那个目录在 .gitignore 里，改了会被依赖更新冲掉），
// 也不重写一套 Wi-Fi 状态机。
#pragma once

// 建工作任务并把请求回调挂到 xz_provision 上，SetupUI 里调一次
void XlProvisionStart();

// 打开配网叠加层并立即拉一次网络列表（LVGL 线程调用）
void XlProvisionOpen();

// 关闭配网叠加层（LVGL 线程调用）
void XlProvisionClose();

// 设置配网叠加层由用户点击“返回”关闭时的通知回调
void XlProvisionSetCloseCallback(void (*cb)());

// 叠加层当前是否打开
bool XlProvisionIsOpen();
