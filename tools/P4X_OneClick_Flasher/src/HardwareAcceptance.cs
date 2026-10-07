// -*- coding: utf-8 -*-
using System.ComponentModel;
using System.Globalization;
using System.IO;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace P4XOneClickFlasher;

internal enum CheckState { Waiting, Passed, Failed, TimedOut, Review, Interrupted, Unconfirmed }

internal sealed class HardwareCheck(string id, string name, string instruction, bool manual = false) : INotifyPropertyChanged
{
    public string Id { get; } = id;
    public string Name { get; } = name;
    public bool Manual { get; } = manual;
    public CheckState State { get; private set; } = manual ? CheckState.Review : CheckState.Waiting;
    public string Detail { get; private set; } = instruction;
    public List<string> Evidence { get; } = [];
    public bool CanConfirm { get; private set; }
    public string ConfirmationVisibility => Manual || Id == "runtime" && State == CheckState.Review ? "Visible" : "Collapsed";
    public string StateText => State switch
    {
        CheckState.Passed => "通过", CheckState.Failed => "失败", CheckState.TimedOut => "超时未确认",
        CheckState.Review => "待人工确认", CheckState.Interrupted => "中断未确认", CheckState.Unconfirmed => "证据不全", _ => "等待日志"
    };
    public string StateColor => State switch
    {
        CheckState.Passed => "#42B883", CheckState.Failed => "#E86666", _ => "#DDA54B"
    };
    public event PropertyChangedEventHandler? PropertyChanged;

    public void Set(CheckState state, string detail, string? evidence = null, bool allowCorrection = false)
    {
        if (State == CheckState.Failed && !allowCorrection) return;
        State = state;
        Detail = detail;
        if (evidence is not null && !Evidence.Contains(evidence))
        {
            if (Evidence.Count == 3) Evidence.RemoveAt(0);
            Evidence.Add(evidence);
        }
        Changed();
    }

    public void EnableConfirmation(bool enabled)
    {
        if (CanConfirm == enabled) return;
        CanConfirm = enabled;
        Changed();
    }

    private void Changed() => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(null));
}

internal sealed class HardwareAcceptance
{
    private static readonly Regex LogLine = new(@"^(?:\[[^\]]+\]\s*)?(?<level>[IWE])\s+\(\d+\)\s+(?<tag>[^:]+):\s*(?<body>.*)$");
    private static readonly Regex SensorSample = new(@"X=\s*(-?\d+) mg\s+Y=\s*(-?\d+) mg\s+Z=\s*(-?\d+) mg");
    private readonly Dictionary<string, HardwareCheck> checks;
    private bool bootSeen, c5Ready, wifiStarted, sensorIdentified, pmuReady, irqReady, keyInterrupt;
    private bool audioReady, soundPlayed, usbReady, usbMounted, touchReady, touchPressed, touchReleased;
    private bool receivedFrames, submittedFrames, sdMounted, sdScanned;
    private int sensorSamples;
    private bool sensorNonzero;
    private bool observedLog;
    private uint lastSensorIrqSequence;
    private int sensorIrqCycles;
    private DateTimeOffset? keyInterruptAt;
    private uint lastKeyIrqSequence;
    public IReadOnlyList<HardwareCheck> Items { get; }
    public string Mac { get; }
    public string Port { get; }
    public DateTimeOffset StartedAt { get; }
    public DateTimeOffset Deadline { get; }
    public bool RequiresBootMarker { get; }
    public string CaptureMode => RequiresBootMarker ? "复位验收" : "仅日志检测";
    public DateTimeOffset? EndedAt { get; private set; }
    public bool AutomaticFinished { get; private set; }
    public string Interruption { get; private set; } = string.Empty;
    public List<string> Notes { get; } = [];
    public HardwareCheck this[string id] => checks[id];
    public string Result => Items.Any(i => i.State == CheckState.Failed) ? "失败" : Interruption.Length > 0 ? "未完成" :
        !AutomaticFinished ? "验收进行中" : Items.Any(i => i.State == CheckState.TimedOut) ? "超时未确认" :
        Items.Any(i => i.State == CheckState.Unconfirmed) ? "证据不全" :
        Items.Any(i => i.State != CheckState.Passed) ? "待人工确认" : "全部通过";

    public HardwareAcceptance(string mac, string port, DateTimeOffset startedAt, TimeSpan? duration = null, bool requireBootMarker = true)
    {
        Mac = mac;
        Port = port;
        StartedAt = startedAt;
        Deadline = startedAt + (duration ?? TimeSpan.FromSeconds(60));
        RequiresBootMarker = requireBootMarker;
        Items = new HardwareCheck[]
        {
            new("boot", "固件启动", "等待本次复位后的主程序启动日志"),
            new("c5", "C5 SDIO / RPC", "等待链路建立及 C5 响应 WiFi 启动"),
            new("wifi", "WiFi 热点扫描", "测试环境需有可发现的 WiFi 热点"),
            new("sd", "SD 卡挂载 / 扫描", "请在验收前插入测试 SD 卡"),
            new("sensor", "SC7A20 识别 / 采样", "等待芯片识别及至少三组三轴数据"),
            new("sensor_irq", "SC7_INT（GPIO32）", "有效中断 0/2；晃动后停稳两次，无需接屏；需新版固件"),
            new("pmu", "AXP2101 通信", "等待芯片识别和中断初始化"),
            new("irq", "AXP_IRQ（GPIO6）", "短按电源键：验证真实 GPIO 中断及低→高电平恢复，无需接屏"),
            new("lcd", "屏幕初始化流程", "等待初始化日志；实际屏幕硬件需接屏确认"),
            new("audio", "音频初始化 / 播放流程", "日志只能证明初始化及播放流程执行"),
            new("usb", "USB OTG 枚举", "请另接功能 USB 口，等待 PC 枚举"),
            new("frames", "副屏接收 / 提交", "请运行 PC 扩展屏驱动并显示画面"),
            new("touch", "触摸初始化 / 事件", "请触摸并松开屏幕，等待按下和抬起日志"),
            new("assets", "MSC U 盘资源", "等待 U 盘资源就绪日志"),
            new("runtime", "运行稳定性 / 错误复核", "观察整个验收期间的异常日志"),
            new("view", "屏幕画面与背光", "看到正确画面、颜色和背光后确认", true),
            new("hear", "扬声器实际发声", "听到开机提示音后确认", true),
            new("accuracy", "触摸位置准确性", "确认 PC 上触摸位置正确后确认", true),
            new("storage", "PC 打开 U 盘", "确认 PC 能打开板载 U 盘并读取文件", true),
        };
        checks = Items.ToDictionary(i => i.Id);
        if (!RequiresBootMarker)
        {
            this["boot"].Set(CheckState.Waiting, "直接读取现有日志；未捕获启动信息时可手动复位并验收");
            AddNote("仅日志检测不主动复位；初始化日志可能已错过，缺少证据的项目保持未确认。");
        }
    }

    public void Observe(string line, DateTimeOffset receivedAt)
    {
        if (AutomaticFinished || receivedAt < StartedAt) return;
        if (receivedAt >= Deadline) { Finish(receivedAt); return; }
        Match match = LogLine.Match(line);
        string tag = match.Success ? match.Groups["tag"].Value.Trim() : string.Empty;
        string text = match.Success ? match.Groups["body"].Value : line;
        string evidence = $"[{receivedAt:HH:mm:ss.fff}] {line}";
        if (tag == "P4_HOST_WIFI" && text.Contains("P4 Hosted WiFi 扫描 Host 启动"))
        {
            if (bootSeen)
            {
                // 不允许将两次启动的成功日志拼成一次合格结果。
                foreach (HardwareCheck item in Items)
                {
                    item.Evidence.Clear();
                    item.Set(item.Manual ? CheckState.Review : CheckState.Waiting, "设备重复启动，需重新验收", allowCorrection: true);
                }
                ResetObservations();
                Fail("runtime", "验收期间发生重复启动，需重新验收", evidence);
            }
            else if (!RequiresBootMarker && observedLog)
            {
                // 首次捕获启动时清除之前的成功证据，避免把启动前后两个运行阶段拼接。
                foreach (HardwareCheck item in Items.Where(i => i.Id != "runtime" && i.State != CheckState.Failed))
                {
                    item.Evidence.Clear();
                    item.Set(item.Manual ? CheckState.Review : CheckState.Waiting, "已捕获新的启动信息，重新等待本次证据", allowCorrection: true);
                }
                ResetObservations();
            }
            bootSeen = true;
            Pass("boot", "已捕获本次主程序启动", evidence);
        }
        string rawText = Regex.Replace(line, @"^\[[^\]]+\]\s*", string.Empty).TrimStart();
        // 普通模块日志可能包含热点名或文件名，不能把其中的错误字样当作系统崩溃。
        bool fatal = !match.Success && (new[] { "Guru Meditation Error", "Brownout detector was triggered", "Stack canary watchpoint triggered", "assert failed:", "abort() was called" }
            .Any(rawText.StartsWith) || Regex.IsMatch(rawText, @"^Core \d+ panic'ed")) ||
            tag == "task_wdt" && text.Contains("Task watchdog got triggered") ||
            tag == "brownout" && text.Contains("Brownout detector was triggered");
        if (fatal)
        {
            Fail("runtime", "检测到崩溃、看门狗或欠压异常", evidence);
            RefreshConfirmation();
            return;
        }
        if (RequiresBootMarker && !bootSeen) return;
        if (!match.Success) return;
        observedLog = true;

        bool knownError = HandleFailure(tag, text, match.Groups["level"].Value, evidence);
        if (knownError && tag == "PMU")
        {
            keyInterrupt = false;
            keyInterruptAt = null;
        }
        if (match.Groups["level"].Value == "E" && !knownError)
        {
            bool tolerated = tag == "gpio" && text.Contains("gpio_install_isr_service(") && text.Contains("GPIO isr service already installed") ||
                tag == "i2s_common" && text.Contains("i2s_channel_disable(") && text.Contains("the channel has not been enabled yet");
            if (tolerated) AddNote("兼容日志：" + evidence);
            else this["runtime"].Set(CheckState.Review, "出现未归类错误，请复核日志后确认", evidence);
        }
        if (tag == "P4_HOST_WIFI")
        {
            c5Ready |= text.Contains("ESP-Hosted SDIO 链路初始化完成");
            wifiStarted |= text.Contains("P4 Hosted WiFi 已启动，C5 已响应 Req_WifiStart");
            if (c5Ready && wifiStarted) Pass("c5", "链路已建立且 C5 已响应 RPC", evidence);
            Match aps = Regex.Match(text, @"扫描完成：共发现 (\d+) 个热点");
            if (aps.Success && wifiStarted)
            {
                if (int.TryParse(aps.Groups[1].Value, out int count) && count > 0) Pass("wifi", $"扫描发现 {count} 个热点", evidence);
                else if (this["wifi"].State != CheckState.Passed) this["wifi"].Set(CheckState.Review, "扫描完成但没有热点，RF 功能尚未确认；请检查测试环境后重验", evidence);
            }
            else if (aps.Success && !RequiresBootMarker)
                Partial("wifi", "已收到热点扫描结果；未捕获 WiFi 启动响应，初始化尚未确认", evidence);
            if (text.Contains("本次扫描没有发现 WiFi 热点") && this["wifi"].State != CheckState.Passed)
                this["wifi"].Set(CheckState.Review, "未发现热点，需检查测试环境后重新验收", evidence);
            if (text.Contains("屏幕初始化成功并开启背光")) Pass("lcd", "初始化及背光控制流程完成；实际屏幕硬件需接屏确认", evidence);
        }
        if (tag == "SD扫描器")
        {
            sdMounted |= text.Contains("文件系统挂载成功");
            if (!RequiresBootMarker) sdMounted |= text.Contains("SD卡扫描完成，保持挂载状态: 已挂载");
            sdScanned |= text.Contains("扫描完成！共发现") || text.Contains("SD卡扫描完成，保持挂载状态: 已挂载");
            if (sdMounted && sdScanned) Pass("sd", "已挂载测试卡并完成目录扫描（未测试写入）", evidence);
        }
        if (tag == "SC7A20")
        {
            sensorIdentified |= text.Contains("找到 SC7A20") && text.Contains("WHO_AM_I=0x11");
            Match sample = SensorSample.Match(text);
            if (sample.Success && sensorSamples < 3 && (sensorIdentified || !RequiresBootMarker) &&
                int.TryParse(sample.Groups[1].Value, out int x) && int.TryParse(sample.Groups[2].Value, out int y) && int.TryParse(sample.Groups[3].Value, out int z))
            {
                sensorSamples++;
                sensorNonzero |= x != 0 || y != 0 || z != 0;
                this["sensor"].Set(CheckState.Waiting, $"{(sensorIdentified ? "已识别芯片，" : "未捕获芯片 ID，")}采样 {sensorSamples}/3 组", evidence);
            }
            if (!sensorIdentified && sensorSamples >= 3 && !RequiresBootMarker)
                Partial("sensor", sensorNonzero ? "收到三组三轴数据且不全为零；芯片 ID 未确认" : "三组数据均为零，且未捕获芯片 ID，需检查后重验", evidence);
            if (sensorIdentified && sensorSamples >= 3 && this["sensor"].State != CheckState.Passed)
            {
                if (sensorNonzero) Pass("sensor", "芯片 ID 正确，连续三组三轴数据有效（未校准精度）", evidence);
                else this["sensor"].Set(CheckState.Review, "三组数据均为零，需检查传感器及测试环境后重验", evidence);
            }
        }
        if (tag == "SC7_INT")
        {
            if (text.Contains("中断测试就绪"))
                Partial("sensor_irq", $"INT1 测试已就绪，有效中断 {Math.Min(sensorIrqCycles, 2)}/2；晃动后停稳两次", evidence);
            Match irq = Regex.Match(text, @"^事件 #(\d+)：来源=(GPIO中断|轮询)，GPIO=(\d+)，INT1_SRC=0x([0-9A-Fa-f]{2})，触发电平=([01])，清除后电平=([01])$");
            if (irq.Success && uint.TryParse(irq.Groups[1].Value, out uint sequence) && sequence > lastSensorIrqSequence)
            {
                lastSensorIrqSequence = sequence;
                byte source = byte.Parse(irq.Groups[4].Value, NumberStyles.HexNumber, CultureInfo.InvariantCulture);
                bool valid = irq.Groups[2].Value == "GPIO中断" && irq.Groups[3].Value == "32" &&
                    (source & 0xC0) == 0x40 && (source & 0x2A) != 0 &&
                    irq.Groups[5].Value == "1" && irq.Groups[6].Value == "0";
                if (valid)
                {
                    sensorIrqCycles++;
                    if (sensorIrqCycles >= 2) Pass("sensor_irq", "已两次确认 GPIO32 真实中断、有效运动状态及高电平清除后恢复为低", evidence);
                    else if (this["sensor_irq"].State != CheckState.Passed)
                        this["sensor_irq"].Set(CheckState.Unconfirmed, "有效中断 1/2：GPIO32 高→低已确认，请再次晃动后停稳", evidence);
                }
                else
                {
                    string reason = irq.Groups[3].Value != "32" ? "日志引脚与 GPIO32 接线不符" :
                        irq.Groups[2].Value != "GPIO中断" ? "仅有轮询状态，尚未确认 GPIO 中断" :
                        (source & 0xC0) != 0x40 || (source & 0x2A) == 0 ? "缺少高阈值运动事件；静止低事件不能通过，请更新固件" :
                        irq.Groups[5].Value != "1" ? "未确认触发高电平" : "清除后仍高，请停稳后重试";
                    if (this["sensor_irq"].State != CheckState.Passed)
                        this["sensor_irq"].Set(CheckState.Unconfirmed, $"有效中断 {Math.Min(sensorIrqCycles, 2)}/2；{reason}", evidence);
                }
            }
        }
        if (tag == "PMU")
        {
            pmuReady |= text.Contains("AXP2101 芯片 ID:");
            irqReady |= text.Contains("AXP2101 中断测试就绪");
            if (pmuReady && irqReady) Pass("pmu", "芯片识别成功，中断初始化完成", evidence);
            Match key = Regex.Match(text, @"中断 #(\d+)：INTSTS=0x([0-9A-Fa-f]{6}) → (.+)（IRQ 脚=([01])(?:，来源=(GPIO中断|兜底轮询))?）$");
            if (key.Success)
            {
                keyInterrupt = uint.TryParse(key.Groups[1].Value, out uint sequence) && sequence > lastKeyIrqSequence &&
                    uint.Parse(key.Groups[2].Value, NumberStyles.HexNumber, CultureInfo.InvariantCulture) != 0 &&
                    key.Groups[3].Value.Contains("按键") && key.Groups[4].Value == "0" && key.Groups[5].Value == "GPIO中断";
                if (uint.TryParse(key.Groups[1].Value, out uint observedSequence)) lastKeyIrqSequence = Math.Max(lastKeyIrqSequence, observedSequence);
                keyInterruptAt = keyInterrupt ? receivedAt : null;
                if (keyInterrupt) Partial("irq", "已收到按键 GPIO 中断且 IRQ 为低，等待清除后恢复高电平", evidence);
                else if (text.Contains("按键")) Partial("irq", "按键状态已响应，但缺少真实 GPIO 中断及低电平证据；旧固件需升级以记录中断来源", evidence);
            }
            if (Regex.IsMatch(text, @"清除后 AXP_IRQ=[01](?:\D|$)"))
            {
                bool currentKey = keyInterrupt && keyInterruptAt is not null && receivedAt - keyInterruptAt.Value <= TimeSpan.FromSeconds(2);
                if (currentKey && Regex.IsMatch(text, @"清除后 AXP_IRQ=1(?:\D|$)"))
                    Pass("irq", "按键触发 GPIO 中断，IRQ 低电平在清除后恢复为高", evidence);
                else if (currentKey)
                    Fail("irq", "按键中断清除后 IRQ 仍为低，请检查中断状态和引脚电平", evidence);
                keyInterrupt = false;
                keyInterruptAt = null;
            }
        }
        if (tag == "ES8389_SOUND")
        {
            audioReady |= text.Contains("ES8389 音频初始化完成");
            soundPlayed |= text.Contains("开机提示音播放完成");
            if (audioReady && soundPlayed) Pass("audio", "Codec 初始化及播放流程完成，实际声音需人工确认", evidence);
            else if (!RequiresBootMarker && soundPlayed) Partial("audio", "已捕获播放完成日志；Codec 初始化未确认", evidence);
        }
        usbReady |= tag == "P4_HOST_WIFI" && text.Contains("USB 副屏服务已就绪") || tag == "usb_screen" && text.Contains("USB 副屏已启动");
        usbMounted |= tag == "usb_screen_usb" && text.Contains("USB 设备已挂载");
        if (usbReady && usbMounted) Pass("usb", "USB OTG 设备已由 PC 枚举", evidence);
        else if (!RequiresBootMarker && usbMounted && !usbReady) Partial("usb", "PC 已枚举 USB 设备；副屏服务初始化日志未确认", evidence);
        if (tag == "app_vendor" && Rate(text, @"完整帧=([0-9.]+)帧/秒") > 0) receivedFrames = true;
        if (tag == "usb_screen_lcd" && Rate(text, @"副屏提交统计：([0-9.]+)帧/秒") > 0) submittedFrames = true;
        if (receivedFrames && submittedFrames && this["frames"].State == CheckState.Waiting)
            Pass("frames", "收到完整图像帧并完成显示提交，实际画面需人工确认", evidence);
        if (tag == "usb_screen_touch")
        {
            touchReady |= text.Contains("触摸已接入 HID");
            touchPressed |= text.Contains("触摸按下：面板(");
            touchReleased |= text.Contains("触摸抬起");
            if (touchReady && touchPressed && touchReleased) Pass("touch", "已初始化并收到触摸按下、抬起事件", evidence);
            else if (!RequiresBootMarker && touchPressed && touchReleased) Partial("touch", "已收到触摸按下及抬起事件；HID 初始化未确认", evidence);
        }
        if (tag == "usb_screen_assets" && text.Contains("assets 块设备已由 MSC 独占")) Pass("assets", "MSC 资源已就绪，PC 读取文件需人工确认", evidence);
        RefreshConfirmation();
    }

    private bool HandleFailure(string tag, string text, string level, string evidence)
    {
        string? id = tag switch
        {
            "SC7_INT" when level == "E" => "sensor_irq",
            "SC7A20" when level == "E" => "sensor",
            "PMU" when level == "E" || text.Contains("寄存器读取失败") || text.Contains("寄存器写入失败") => "pmu",
            "PMU" when text.Contains("仍为低但未收到 GPIO 中断") => "irq",
            "SD扫描器" when level == "E" || text.Contains("无法打开") || text.Contains("挂载失败") => "sd",
            "ES8389_SOUND" when level == "E" => "audio",
            "axs15260_lcd" when level == "E" => "lcd",
            "st7701_lcd" when level == "E" => "lcd",
            "cst826_touch" when level == "E" => "touch",
            "usb_screen_assets" when level == "E" => "assets",
            "usb_screen_touch" when level == "E" || text.Contains("触摸读取持续失败") => "touch",
            "usb_screen_lcd" when level == "E" || Regex.Matches(text, @"(?:解码失败|显示失败)=(\d+)")
                .Any(m => double.TryParse(m.Groups[1].Value, out double count) && count > 0) => "frames",
            "usb_screen_usb" when level == "E" => "usb",
            "usb_screen_msc" when text.Contains("MSC 读失败") || text.Contains("MSC 写失败") => "assets",
            "usb_screen" when text.Contains("触摸初始化失败") => "touch",
            "usb_screen" when text.Contains("assets 分区挂载失败") => "assets",
            "usb_screen" when level == "E" => "usb",
            "P4_HOST_WIFI" when text.Contains("SD卡 Slot 0 初始化或扫描失败") => "sd",
            "P4_HOST_WIFI" when text.Contains("屏幕初始化失败") => "lcd",
            "P4_HOST_WIFI" when text.Contains("USB 副屏启动失败") => "usb",
            "P4_HOST_WIFI" when text.Contains("SDIO 链路初始化失败") || text.Contains("显式初始化 ESP-Hosted 传输层失败") || text.Contains("启动 Hosted WiFi 失败") => "c5",
            "P4_HOST_WIFI" when text.Contains("发起 WiFi 扫描失败") || text.Contains("获取扫描到的 AP 数量失败") || text.Contains("读取 AP 扫描结果失败") => "wifi",
            _ => null
        };
        if (id is null) return false;
        Fail(id, text, evidence);
        return true;
    }

    public void Finish(DateTimeOffset now)
    {
        if (AutomaticFinished) return;
        AutomaticFinished = true;
        EndedAt = now;
        foreach (HardwareCheck item in Items.Where(i => i.State == CheckState.Waiting && i.Id != "runtime"))
            item.Set(Interruption.Length == 0 ? CheckState.TimedOut : CheckState.Interrupted, item.Detail + "；采集结束，缺少通过证据");
        if (this["sensor_irq"].State == CheckState.TimedOut)
            this["sensor_irq"].Set(CheckState.TimedOut, "未捕获 SC7_INT 日志；请确认已更新中断测试固件，并在采集期间晃动后停稳两次");
        if (this["runtime"].State == CheckState.Waiting)
            this["runtime"].Set(Interruption.Length > 0 ? CheckState.Interrupted : bootSeen || !RequiresBootMarker && observedLog ? CheckState.Passed : CheckState.TimedOut,
                Interruption.Length > 0 ? "采集中断，未完成稳定性观察" :
                bootSeen || !RequiresBootMarker && observedLog ? "采集期间有运行日志，未见崩溃或未归类错误（不代表长期稳定性）" : "没有有效运行日志，无法评估运行状态");
        RefreshConfirmation();
    }

    public void Interrupt(string reason, DateTimeOffset now)
    {
        if (AutomaticFinished) return;
        Interruption = reason;
        Finish(now);
    }

    public bool Confirm(string id, bool passed, DateTimeOffset now)
    {
        if (!checks.TryGetValue(id, out HardwareCheck? item) || !item.CanConfirm || Interruption.Length > 0) return false;
        item.Set(passed ? CheckState.Passed : CheckState.Failed, passed ? "操作员已确认" : "操作员确认异常",
            $"[{now:yyyy-MM-dd HH:mm:ss.fff zzz}] 操作员：{(passed ? "通过" : "异常")}", allowCorrection: item.Manual);
        RefreshConfirmation();
        return true;
    }

    private void RefreshConfirmation()
    {
        foreach ((string id, string[] dependencies) in new (string, string[])[]
        {
            ("view", ["lcd", "usb", "frames"]), ("hear", ["audio"]), ("accuracy", ["touch", "usb"]), ("storage", ["assets", "usb"])
        })
        {
            bool enabled = Interruption.Length == 0 && dependencies.All(d => this[d].State == CheckState.Passed);
            this[id].EnableConfirmation(enabled);
            if (!enabled && this[id].State == CheckState.Passed)
                this[id].Set(CheckState.Review, "依赖项目失去通过条件，需重新验收", allowCorrection: true);
        }
        this["runtime"].EnableConfirmation(Interruption.Length == 0 && (bootSeen || !RequiresBootMarker && observedLog) && this["runtime"].State == CheckState.Review);
    }

    private void ResetObservations()
    {
        c5Ready = wifiStarted = sensorIdentified = pmuReady = irqReady = keyInterrupt = false;
        audioReady = soundPlayed = usbReady = usbMounted = touchReady = touchPressed = touchReleased = false;
        receivedFrames = submittedFrames = sdMounted = sdScanned = sensorNonzero = false;
        sensorSamples = 0;
        sensorIrqCycles = 0;
        lastSensorIrqSequence = 0;
        lastKeyIrqSequence = 0;
        keyInterruptAt = null;
        observedLog = false;
    }

    private void Pass(string id, string detail, string evidence)
    {
        if (this[id].State != CheckState.Passed) this[id].Set(CheckState.Passed, detail, evidence);
    }
    private void Fail(string id, string detail, string evidence) => this[id].Set(CheckState.Failed, detail, evidence);
    private void Partial(string id, string detail, string evidence)
    {
        if (this[id].State is CheckState.Waiting or CheckState.Unconfirmed) this[id].Set(CheckState.Unconfirmed, detail, evidence);
    }
    private void AddNote(string note) { if (Notes.Count < 10) Notes.Add(note); }
    private static double Rate(string text, string pattern)
    {
        Match match = Regex.Match(text, pattern);
        return match.Success && double.TryParse(match.Groups[1].Value, NumberStyles.Float, CultureInfo.InvariantCulture, out double rate) ? rate : 0;
    }

    public string SaveReport(string directory, string firmware, string deviceLogPath)
    {
        Directory.CreateDirectory(directory);
        string path = Path.Combine(directory, $"硬件验收_{StartedAt:yyyyMMdd_HHmmss_fff}_{BurnService.FileSafeMac(Mac)}.json");
        var report = new
        {
            设备MAC = Mac, 串口 = Port, 采集模式 = CaptureMode, 固件 = firmware, 开始时间 = StartedAt, 自动采集截止时间 = Deadline,
            自动采集结束时间 = EndedAt, 结果 = Result, 中断原因 = Interruption, 设备日志 = deviceLogPath,
            报告更新时间 = DateTimeOffset.Now,
            说明 = "基于固件日志的功能验收；画面、声音、触摸准确性和U盘读取需操作员确认，未覆盖长期稳定性及电气指标。",
            项目 = Items.Select(i => new { 项目 = i.Name, 状态 = i.StateText, 说明 = i.Detail, 证据 = i.Evidence.ToArray() }).ToArray(),
            兼容日志说明 = Notes.ToArray()
        };
        File.WriteAllText(path, JsonSerializer.Serialize(report, new JsonSerializerOptions
        {
            WriteIndented = true, Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping
        }), new UTF8Encoding(false));
        return path;
    }
}
