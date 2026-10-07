// -*- coding: utf-8 -*-
using System.Collections.Concurrent;
using System.Diagnostics;
using System.IO;
using System.Media;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Documents;
using System.Windows.Media;
using System.Windows.Threading;

namespace P4XOneClickFlasher;

public partial class MainWindow : Window
{
    private const int MonitorBaud = 115200;
    private const int MaxDeviceLogLines = 5000;
    // USB-Serial-JTAG 在芯片复位时会重新枚举，消失不足这个时间视为同一台设备仍在线
    private static readonly TimeSpan RemovalDebounce = TimeSpan.FromSeconds(5);

    private static readonly Brush AccentBrush = Freeze(new SolidColorBrush(Color.FromRgb(57, 126, 220)));
    private static readonly Brush SuccessBrush = Freeze(new SolidColorBrush(Color.FromRgb(66, 184, 131)));
    private static readonly Brush WarningBrush = Freeze(new SolidColorBrush(Color.FromRgb(221, 165, 75)));
    private static readonly Brush ErrorBrush = Freeze(new SolidColorBrush(Color.FromRgb(232, 102, 102)));
    private static readonly Brush LogInfoBrush = Freeze(new SolidColorBrush(Color.FromRgb(126, 200, 150)));
    private static readonly Brush LogPlainBrush = Freeze(new SolidColorBrush(Color.FromRgb(183, 199, 216)));
    private static readonly Regex AnsiEscape = new(@"\x1B\[[0-9;]*[A-Za-z]", RegexOptions.Compiled);

    private readonly DispatcherTimer deviceTimer;
    private readonly DispatcherTimer drainTimer;
    private readonly ConcurrentQueue<(int Generation, string Text, DateTimeOffset ReceivedAt)> acceptanceLines = new();
    private readonly ConcurrentQueue<(string Text, Brush? Brush)> deviceLines = new();
    private readonly Dictionary<string, DateTime> handledDevices = new(StringComparer.OrdinalIgnoreCase);
    private readonly string logDirectory;
    private BurnService? burnService;

    private IReadOnlyList<EspDevice> lastDevices = Array.Empty<EspDevice>();
    private bool payloadReady;
    private bool polling;
    private bool isBusy;
    private bool autoBurnEnabled;
    private bool verifyingPayload;
    private bool isClosing;
    private int okCount;
    private int failCount;

    private string? monitorMac;
    private SerialMonitor? monitor;
    private StreamWriter? deviceLogWriter;
    private string? deviceLogPath;
    private bool monitorOpenErrorShown;
    private HardwareAcceptance? acceptance;
    private int acceptanceGeneration;
    private int nextAcceptanceGeneration;
    private bool autoAcceptancePending;
    private DateTime acceptanceReconnectUntil;
    private string acceptanceReportPath = string.Empty;
    private string acceptanceLogPath = string.Empty;
    private EspDevice? pendingAcceptanceDevice;
    private DateTimeOffset monitorWaitStartedAt;
    private bool resetOnMonitorConnect;
    private bool monitorWasFlashed;

    public MainWindow()
    {
        InitializeComponent();
        string toolVersion = typeof(MainWindow).Assembly.GetName().Version?.ToString(3) ?? "未知";
        ToolVersionText.Text = "日志检测与硬件验收 · " + toolVersion;
        Title += " " + toolVersion;
        Height = Math.Min(Height, Math.Max(MinHeight, SystemParameters.WorkArea.Height - 48));
        logDirectory = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData),
            "P4XOneClickFlasher",
            "logs");

        LoadFirmwareInfo();
        SetButtonsEnabled(true);
        AppendBurnLog("仅日志检测模式：自动烧录已关闭，连接后直接读取日志，不自动复位。");

        deviceTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(700) };
        deviceTimer.Tick += async (_, _) => await PollDevicesAsync();
        drainTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(100) };
        drainTimer.Tick += (_, _) =>
        {
            DrainDeviceLines();
            UpdateAcceptance();
        };

        Loaded += async (_, _) =>
        {
            drainTimer.Start();
            deviceTimer.Start();
            await PollDevicesAsync();
        };
        Closing += MainWindow_Closing;
    }

    private static Brush Freeze(SolidColorBrush brush)
    {
        brush.Freeze();
        return brush;
    }

    private void LoadFirmwareInfo()
    {
        string infoPath = Path.Combine(AppContext.BaseDirectory, "firmware-info.ini");
        Dictionary<string, string> info = new(StringComparer.OrdinalIgnoreCase);
        try
        {
            if (File.Exists(infoPath))
            {
                foreach (string rawLine in File.ReadAllLines(infoPath, Encoding.UTF8))
                {
                    int separator = rawLine.IndexOf('=');
                    if (separator > 0) info[rawLine[..separator].Trim()] = rawLine[(separator + 1)..].Trim();
                }
            }
        }
        catch (Exception exception) { AppendBurnLog("烧录包信息读取失败，仍可检测日志：" + exception.Message); }

        FirmwareTargetText.Text = info.GetValueOrDefault("Target", "ESP32-P4X AIBox");
        FirmwareVersionText.Text =
            $"版本 {info.GetValueOrDefault("Version", "未知")}  ·  IDF {info.GetValueOrDefault("IdfVersion", "未知")}\n" +
            $"打包 {info.GetValueOrDefault("BuildTime", "未知")}";
    }

    private async Task<bool> VerifyPayloadAsync()
    {
        payloadReady = false;
        SetStatus("正在校验固件包……", AccentBrush);
        try
        {
            burnService = new BurnService(AppContext.BaseDirectory, logDirectory);
            await Task.Run(burnService.VerifyPayload);
            LoadFirmwareInfo();
            payloadReady = true;
            long totalKb = burnService.Layout.TotalBytes / 1024;
            AppendBurnLog($"固件包 SHA256 校验通过：{burnService.Layout.Segments.Count} 个分段，共 {totalKb} KB。");
            foreach (FlashSegment segment in burnService.Layout.Segments)
            {
                AppendBurnLog($"  0x{segment.Offset:X6}  {segment.FileName}  ({segment.Size / 1024} KB)");
            }
            return true;
        }
        catch (Exception exception)
        {
            SetStatus("无法启用烧录，继续仅日志检测：" + exception.Message, WarningBrush);
            AppendBurnLog("固件包校验失败，已禁止烧录；日志检测仍可使用：" + exception.Message);
            return false;
        }
    }

    private async Task PollDevicesAsync()
    {
        if (polling || isBusy || isClosing) return;
        polling = true;
        try
        {
            IReadOnlyList<EspDevice> devices;
            try
            {
                devices = await Task.Run(DeviceDetector.Detect);
            }
            catch (Exception exception)
            {
                SetStatus("设备枚举失败：" + exception.Message, ErrorBrush);
                return;
            }

            if (isClosing) return;
            lastDevices = devices;
            ConnectedText.Text = devices.Count == 0
                ? "已连接：无"
                : "已连接：" + string.Join("   ", devices.Select(d => $"{d.PortName} · {d.Mac}"));

            DateTime now = DateTime.Now;
            foreach (EspDevice device in devices)
            {
                if (handledDevices.ContainsKey(device.Mac)) handledDevices[device.Mac] = now;
            }
            foreach (string mac in handledDevices.Where(p => now - p.Value > RemovalDebounce).Select(p => p.Key).ToList())
            {
                if (mac.Equals(monitorMac, StringComparison.OrdinalIgnoreCase) && now < acceptanceReconnectUntil) continue;
                handledDevices.Remove(mac);
                AppendBurnLog($"设备 {mac} 已拔出，可以接入下一台。");
                if (mac.Equals(monitorMac, StringComparison.OrdinalIgnoreCase)) EndMonitor("设备已拔出");
            }

            if (monitorMac is not null && monitor is null)
            {
                EspDevice? monitored = devices.FirstOrDefault(d => d.Mac.Equals(monitorMac, StringComparison.OrdinalIgnoreCase));
                if (monitored is not null) TryOpenMonitor(monitored);
            }

            EspDevice? candidate = devices.FirstOrDefault(d => !handledDevices.ContainsKey(d.Mac));
            if (candidate is not null)
            {
                if (monitorMac is not null && devices.Any(d => d.Mac.Equals(monitorMac, StringComparison.OrdinalIgnoreCase)))
                {
                    SetStatus("当前设备仍在线，请先完成验收并拔出，再处理下一台", WarningBrush);
                    return;
                }
                await HandleDetectedDeviceAsync(candidate);
                return;
            }

            if (monitor is not null)
            {
                SetStatus(acceptance is null ? $"正在读取 {monitor.PortName} 日志" :
                    $"{(monitorWasFlashed ? "烧录成功" : "日志检测")} · 硬件验收：{acceptance.Result}（{monitor.PortName}）", AcceptanceBrush());
            }
            else if (monitorMac is not null)
            {
                SetStatus("等待设备重新连接以显示日志……", AccentBrush);
            }
            else if (devices.Count > 0)
            {
                SetStatus("当前设备已处理，请拔出后接入下一台", WarningBrush);
            }
            else
            {
                SetStatus(autoBurnEnabled ? "等待设备接入（自动烧录已启用）" : "等待设备接入（仅日志检测）", AccentBrush);
            }
        }
        finally
        {
            polling = false;
        }
    }

    private async Task HandleDetectedDeviceAsync(EspDevice device)
    {
        if (isClosing) return;
        if (autoBurnEnabled && payloadReady && !verifyingPayload)
        {
            AppendBurnLog($"检测到新设备 {device.PortName}（{device.Mac}），自动开始烧录。");
            await BurnAsync(device);
        }
        else
        {
            EndMonitor("切换检测设备");
            handledDevices[device.Mac] = DateTime.Now;
            ClearDeviceLog();
            StartLogOnlySession(device);
            SetStatus($"检测到 {device.PortName}，正在连接日志串口……", AccentBrush);
        }
    }

    private async Task BurnAsync(EspDevice device)
    {
        if (!autoBurnEnabled || !payloadReady || verifyingPayload || burnService is null || isBusy || isClosing) return;
        isBusy = true;
        EndMonitor(null);
        handledDevices[device.Mac] = DateTime.Now;

        SetButtonsEnabled(false);
        BurnProgressBar.Value = 0;
        BurnProgressBar.IsIndeterminate = true;
        LogHintText.Text = "正在烧录";
        BurnLogTextBox.Clear();
        ClearDeviceLog();
        SetStatus($"正在烧录 {device.PortName}，请勿拔线或断电……", AccentBrush);
        AppendBurnLog($"目标设备：{device.PortName}  MAC {device.Mac}");

        BurnResult result;
        try
        {
            Progress<string> logProgress = new(AppendBurnLog);
            Progress<double> percentProgress = new(value =>
            {
                BurnProgressBar.IsIndeterminate = false;
                BurnProgressBar.Value = value;
                LogHintText.Text = $"正在烧录 {value:0}%";
            });
            result = await burnService.RunAsync(device, logProgress, percentProgress);
        }
        catch (Exception exception)
        {
            result = new BurnResult { Success = false, Message = "执行烧录失败：" + exception.Message };
        }

        handledDevices[device.Mac] = DateTime.Now;
        BurnProgressBar.IsIndeterminate = false;
        BurnProgressBar.Value = result.Success ? 100 : 0;
        AppendRecord(device, result);
        if (!string.IsNullOrEmpty(result.LogError)) AppendBurnLog("警告：" + result.LogError);

        if (result.Success)
        {
            okCount++;
            SetStatus($"烧录成功（{result.Duration.TotalSeconds:0.0} 秒），正在打开设备日志……", SuccessBrush);
            LogHintText.Text = "完成";
            AppendBurnLog($"烧录成功，用时 {result.Duration.TotalSeconds:0.0} 秒。");
            if (!string.IsNullOrEmpty(result.LogPath)) AppendBurnLog("完整记录：" + result.LogPath);
            StartMonitorSession(device);
            _ = PlayCompletionSoundAsync();
        }
        else
        {
            failCount++;
            SetStatus("烧录失败：" + result.Message, ErrorBrush);
            LogHintText.Text = "需要处理";
            AppendBurnLog("烧录失败：" + result.Message);
            if (!string.IsNullOrEmpty(result.LogPath)) AppendBurnLog("完整记录：" + result.LogPath);
            AppendBurnLog("拔出重插或点击“重新烧录当前设备”重试。");
            SystemSounds.Hand.Play();
        }
        CompletedCountText.Text = $"本次成功 {okCount} 台 · 失败 {failCount} 台";

        isBusy = false;
        SetButtonsEnabled(true);
    }

    private void StartMonitorSession(EspDevice device)
    {
        monitorWasFlashed = true;
        resetOnMonitorConnect = true;
        PrepareMonitorSession(device);
    }

    private void StartLogOnlySession(EspDevice device)
    {
        monitorWasFlashed = false;
        resetOnMonitorConnect = false;
        PrepareMonitorSession(device);
        AppendBurnLog($"仅日志检测 {device.PortName}（{device.Mac}），不执行烧录或自动复位。");
    }

    private void PrepareMonitorSession(EspDevice device)
    {
        acceptance = null;
        acceptanceReportPath = string.Empty;
        AcceptanceGrid.ItemsSource = null;
        AcceptanceSummaryText.Text = resetOnMonitorConnect ? "等待日志串口连接，连接后自动复位并验收" : "等待日志串口连接，直接检测现有设备日志";
        AcceptanceReportText.Text = string.Empty;
        autoAcceptancePending = true;
        pendingAcceptanceDevice = device;
        monitorWaitStartedAt = DateTimeOffset.Now;
        acceptanceReconnectUntil = DateTime.Now.AddSeconds(15);
        monitorMac = device.Mac;
        monitorOpenErrorShown = false;
        try
        {
            Directory.CreateDirectory(logDirectory);
            deviceLogPath = Path.Combine(logDirectory, $"设备日志_{DateTime.Now:yyyyMMdd_HHmmss}_{BurnService.FileSafeMac(device.Mac)}.txt");
            deviceLogWriter = new StreamWriter(deviceLogPath, false, new UTF8Encoding(false)) { AutoFlush = true };
        }
        catch (Exception exception)
        {
            deviceLogWriter = null;
            deviceLogPath = null;
            AppendBurnLog("无法创建设备日志文件：" + exception.Message);
        }
        acceptanceLogPath = deviceLogPath ?? string.Empty;
        MonitorHintText.Text = "等待日志串口连接";
        EnqueueSystemLine($"—— 设备 {device.Mac}：{(monitorWasFlashed ? "烧录完成，等待串口重新连接" : "仅日志检测，不自动烧录或复位")} ——");
    }

    private void TryOpenMonitor(EspDevice device)
    {
        try
        {
            SerialMonitor opened = SerialMonitor.Open(device.PortName, MonitorBaud);
            opened.LineReceived += line =>
            {
                deviceLines.Enqueue((line, null));
                int generation = Volatile.Read(ref acceptanceGeneration);
                if (generation != 0) acceptanceLines.Enqueue((generation, line, DateTimeOffset.Now));
            };
            opened.Disconnected += () => Dispatcher.BeginInvoke(() => OnMonitorDisconnected(opened));
            monitor = opened;
            // 日志检测先建立会话再启动读取，避免漏掉连接时的首批日志。
            bool beginWithReset = autoAcceptancePending && resetOnMonitorConnect;
            if (autoAcceptancePending && !resetOnMonitorConnect)
            {
                BeginAcceptance(false);
                autoAcceptancePending = false;
            }
            opened.Start();
            monitorOpenErrorShown = false;
            MonitorHintText.Text = $"{device.PortName} · {MonitorBaud}";
            EnqueueSystemLine($"—— 已连接 {device.PortName}，开始接收设备日志 ——");
            if (beginWithReset)
            {
                autoAcceptancePending = false;
                BeginAcceptance(true);
            }
        }
        catch (Exception exception)
        {
            if (!monitorOpenErrorShown)
            {
                monitorOpenErrorShown = true;
                EnqueueSystemLine($"—— 暂时无法打开 {device.PortName}（{exception.Message}），持续重试 ——");
            }
        }
    }

    private void OnMonitorDisconnected(SerialMonitor source)
    {
        if (!ReferenceEquals(source, monitor)) return;
        source.Dispose();
        monitor = null;
        MonitorHintText.Text = "串口断开，等待重连";
        EnqueueSystemLine("—— 串口断开（设备复位或已拔出），等待重新连接 ——");
    }

    private void EndMonitor(string? reason)
    {
        monitor?.Dispose();
        monitor = null;
        UpdateAcceptance();
        Volatile.Write(ref acceptanceGeneration, 0);
        if (acceptance is null && autoAcceptancePending && pendingAcceptanceDevice is not null)
        {
            acceptance = new HardwareAcceptance(pendingAcceptanceDevice.Mac, pendingAcceptanceDevice.PortName, monitorWaitStartedAt,
                requireBootMarker: resetOnMonitorConnect);
            AcceptanceGrid.ItemsSource = acceptance.Items;
        }
        if (acceptance is not null)
        {
            acceptance.Interrupt(reason ?? "开始下一次烧录", DateTimeOffset.Now);
            SaveAcceptanceReport();
            RenderAcceptance();
        }
        autoAcceptancePending = false;
        pendingAcceptanceDevice = null;
        if (monitorMac is not null && reason is not null)
        {
            EnqueueSystemLine($"—— {reason}，日志已保存 ——");
        }
        // 串口线程已经停止，不会再入队；结束时必须写完全部积压日志。
        while (!deviceLines.IsEmpty) DrainDeviceLines();
        if (deviceLogWriter is not null)
        {
            deviceLogWriter.Dispose();
            deviceLogWriter = null;
            if (deviceLogPath is not null) AppendBurnLog("设备日志已保存：" + deviceLogPath);
        }
        deviceLogPath = null;
        monitorMac = null;
        MonitorHintText.Text = "未连接";
    }

    private void EnqueueSystemLine(string text) => deviceLines.Enqueue((text, AccentBrush));

    private void DrainDeviceLines(int maxLines = 400)
    {
        if (deviceLines.IsEmpty) return;
        FlowDocument document = DeviceLogBox.Document;
        int processed = 0;
        while (processed < maxLines && deviceLines.TryDequeue(out (string Text, Brush? Brush) item))
        {
            processed++;
            string clean = AnsiEscape.Replace(item.Text, string.Empty);
            Brush brush = item.Brush ?? PickBrush(clean);
            document.Blocks.Add(new Paragraph(new Run(clean) { Foreground = brush }) { Margin = new Thickness(0) });
            try
            {
                deviceLogWriter?.WriteLine($"[{DateTime.Now:HH:mm:ss.fff}] {clean}");
            }
            catch
            {
                // 日志文件写失败不影响界面显示。
            }
        }

        int overflow = document.Blocks.Count - MaxDeviceLogLines;
        for (int i = 0; i < overflow; i++) document.Blocks.Remove(document.Blocks.FirstBlock);
        if (AutoScrollCheckBox.IsChecked == true) DeviceLogBox.ScrollToEnd();
    }

    private static Brush PickBrush(string line)
    {
        if (line.StartsWith("E (", StringComparison.Ordinal)) return ErrorBrush;
        if (line.StartsWith("W (", StringComparison.Ordinal)) return WarningBrush;
        if (line.StartsWith("I (", StringComparison.Ordinal)) return LogInfoBrush;
        return LogPlainBrush;
    }

    private void ClearDeviceLog()
    {
        // 清屏只处理点击时已排队的内容，避免持续输入让界面一直等待。
        int remaining = deviceLines.Count;
        while (remaining > 0)
        {
            int batch = Math.Min(400, remaining);
            DrainDeviceLines(batch);
            remaining -= batch;
        }
        DeviceLogBox.Document.Blocks.Clear();
    }

    private void AppendRecord(EspDevice device, BurnResult result)
    {
        try
        {
            Directory.CreateDirectory(logDirectory);
            string path = Path.Combine(logDirectory, "烧录记录.csv");
            bool isNew = !File.Exists(path);
            // 带 BOM，Excel 直接双击打开时中文不乱码
            using StreamWriter writer = new(path, true, new UTF8Encoding(true));
            if (isNew) writer.WriteLine("时间,MAC,串口,结果,用时(秒),说明,烧录日志");
            writer.WriteLine(string.Join(',',
                DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss"),
                device.Mac,
                device.PortName,
                result.Success ? "成功" : "失败",
                result.Duration.TotalSeconds.ToString("0.0"),
                Csv(string.IsNullOrEmpty(result.LogError) ? result.Message : result.Message + "；" + result.LogError),
                Csv(result.LogPath)));
        }
        catch (Exception exception)
        {
            AppendBurnLog("写入烧录记录失败：" + exception.Message);
        }
    }

    private static string Csv(string value) => "\"" + value.Replace("\"", "\"\"") + "\"";

    private void SetStatus(string message, Brush brush)
    {
        DeviceStatusText.Text = message;
        DeviceStatusText.Foreground = brush;
        DeviceDot.Fill = brush;
    }

    private void SetButtonsEnabled(bool enabled)
    {
        ReburnButton.IsEnabled = enabled && autoBurnEnabled && payloadReady && !verifyingPayload;
        AutoModeButton.IsEnabled = enabled;
        RetryAcceptanceButton.IsEnabled = enabled;
        CaptureLogsButton.IsEnabled = enabled;
    }

    private void AppendBurnLog(string text)
    {
        if (string.IsNullOrWhiteSpace(text)) return;
        BurnLogTextBox.AppendText($"[{DateTime.Now:HH:mm:ss}] {text}{Environment.NewLine}");
        BurnLogTextBox.ScrollToEnd();
    }

    private async void ReburnButton_Click(object sender, RoutedEventArgs e)
    {
        if (isBusy || !autoBurnEnabled || !payloadReady || verifyingPayload) return;
        EspDevice? target =
            lastDevices.FirstOrDefault(d => d.Mac.Equals(monitorMac, StringComparison.OrdinalIgnoreCase)) ??
            lastDevices.FirstOrDefault();
        if (target is null)
        {
            SetStatus("没有已连接的设备", WarningBrush);
            return;
        }
        AppendBurnLog($"手动重新烧录 {target.PortName}（{target.Mac}）。");
        await BurnAsync(target);
    }

    private void ResetButton_Click(object sender, RoutedEventArgs e)
    {
        if (monitor is null)
        {
            SetStatus("设备日志串口未连接，无法复位", WarningBrush);
            return;
        }
        BeginAcceptance(true);
    }

    private void BeginAcceptance(bool resetDevice)
    {
        if (isBusy || monitor is null || monitorMac is null) return;
        UpdateAcceptance();
        Volatile.Write(ref acceptanceGeneration, 0);
        if (acceptance is not null)
        {
            acceptance.Interrupt("操作员重新开始验收", DateTimeOffset.Now);
            SaveAcceptanceReport();
        }
        while (acceptanceLines.TryDequeue(out _)) { }
        acceptanceReportPath = string.Empty;
        AcceptanceReportText.Text = "新一轮验收正在开始，完成后保存报告";
        try
        {
            // 只有明确点击复位或烧录成功后才复位；日志模式保留设备当前运行状态。
            if (resetDevice) monitor.ResetChip();
            acceptance = new HardwareAcceptance(monitorMac, monitor.PortName, DateTimeOffset.Now, requireBootMarker: resetDevice);
            Volatile.Write(ref acceptanceGeneration, ++nextAcceptanceGeneration);
            acceptanceReconnectUntil = DateTime.Now.AddSeconds(15);
            EnqueueSystemLine(resetDevice ? "—— 复位验收开始：采集 60 秒；短按电源键测试 AXP_IRQ，晃动后停稳两次测试 SC7_INT，触摸屏幕并检查画面与声音 ——" :
                "—— 日志检测开始：采集 60 秒；短按电源键测试 AXP_IRQ，晃动后停稳两次测试 SC7_INT；未捕获的初始化项目保持未确认 ——");
        }
        catch (Exception exception)
        {
            acceptance = new HardwareAcceptance(monitorMac, monitor.PortName, DateTimeOffset.Now);
            acceptance.Interrupt("复位失败：" + exception.Message, DateTimeOffset.Now);
            AppendBurnLog("硬件验收无法开始：" + exception.Message);
            SaveAcceptanceReport();
        }
        AcceptanceGrid.ItemsSource = acceptance.Items;
        RenderAcceptance();
    }

    private void UpdateAcceptance()
    {
        if (acceptance is null && autoAcceptancePending && pendingAcceptanceDevice is not null &&
            DateTimeOffset.Now - monitorWaitStartedAt >= TimeSpan.FromSeconds(60))
        {
            acceptance = new HardwareAcceptance(pendingAcceptanceDevice.Mac, pendingAcceptanceDevice.PortName, monitorWaitStartedAt,
                requireBootMarker: resetOnMonitorConnect);
            acceptance.Interrupt("60 秒内无法连接日志串口，未完成硬件验收", DateTimeOffset.Now);
            autoAcceptancePending = false;
            AcceptanceGrid.ItemsSource = acceptance.Items;
            SaveAcceptanceReport();
        }
        if (acceptance is null) return;
        bool wasFinished = acceptance.AutomaticFinished;
        while (acceptanceLines.TryDequeue(out var item))
        {
            if (item.Generation == Volatile.Read(ref acceptanceGeneration))
                acceptance.Observe(AnsiEscape.Replace(item.Text, string.Empty), item.ReceivedAt);
        }
        if (!acceptance.AutomaticFinished && DateTimeOffset.Now >= acceptance.Deadline) acceptance.Finish(DateTimeOffset.Now);
        if (!wasFinished && acceptance.AutomaticFinished)
        {
            Volatile.Write(ref acceptanceGeneration, 0);
            SaveAcceptanceReport();
            AppendBurnLog("硬件自动检查结束：" + acceptance.Result);
        }
        RenderAcceptance();
    }

    private void RenderAcceptance()
    {
        if (acceptance is null) return;
        int remaining = Math.Max(0, (int)Math.Ceiling((acceptance.Deadline - DateTimeOffset.Now).TotalSeconds));
        int passed = acceptance.Items.Count(i => i.State == CheckState.Passed);
        AcceptanceSummaryText.Text = $"{acceptance.Mac} · {acceptance.CaptureMode} · {acceptance.Result} · 通过 {passed}/{acceptance.Items.Count}" +
            (acceptance.AutomaticFinished ? string.Empty : $" · 剩余 {remaining} 秒");
        AcceptanceSummaryText.Foreground = AcceptanceBrush();
    }

    private Brush AcceptanceBrush() => acceptance?.Result switch
    {
        "全部通过" => SuccessBrush, "失败" => ErrorBrush, _ => WarningBrush
    };

    private void SaveAcceptanceReport()
    {
        if (acceptance is null) return;
        try
        {
            acceptanceReportPath = acceptance.SaveReport(logDirectory, monitorWasFlashed ? FirmwareTargetText.Text + "\n" + FirmwareVersionText.Text :
                "设备现有固件，版本未核实；烧录包信息不代表设备当前版本",
                deviceLogPath ?? acceptanceLogPath);
            AcceptanceReportText.Text = "报告：" + acceptanceReportPath;
        }
        catch (Exception exception)
        {
            AcceptanceReportText.Text = "报告保存失败：" + exception.Message;
            AppendBurnLog(AcceptanceReportText.Text);
        }
    }

    private void RetryAcceptanceButton_Click(object sender, RoutedEventArgs e) => BeginAcceptance(true);
    private void CaptureLogsButton_Click(object sender, RoutedEventArgs e) => BeginAcceptance(false);
    private void SaveAcceptanceButton_Click(object sender, RoutedEventArgs e)
    {
        UpdateAcceptance();
        SaveAcceptanceReport();
    }

    private void ConfirmHardwareButton_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not System.Windows.Controls.Button button || button.Tag is not string id || acceptance is null) return;
        UpdateAcceptance();
        if (!acceptance.Confirm(id, button.Content?.ToString() == "通过", DateTimeOffset.Now)) return;
        RenderAcceptance();
        SaveAcceptanceReport();
    }

    private void ClearLogButton_Click(object sender, RoutedEventArgs e)
    {
        BurnLogTextBox.Clear();
        ClearDeviceLog();
    }

    private async void AutoModeButton_Click(object sender, RoutedEventArgs e)
    {
        if (isBusy || verifyingPayload) return;
        if (AutoModeButton.IsChecked == true)
        {
            verifyingPayload = true;
            SetButtonsEnabled(false);
            bool verified = await VerifyPayloadAsync();
            verifyingPayload = false;
            if (isClosing) return;
            autoBurnEnabled = verified;
            AutoModeButton.IsChecked = verified;
        }
        else autoBurnEnabled = false;
        SetButtonsEnabled(true);
        AutoModeText.Text = autoBurnEnabled ? "自动烧录已启用（新接入设备）" : "仅日志检测 · 自动烧录已关闭";
        AutoModeText.Foreground = autoBurnEnabled ? SuccessBrush : WarningBrush;
        LogHintText.Text = autoBurnEnabled ? "自动烧录监测中" : "仅日志检测";
        AppendBurnLog(autoBurnEnabled ? "自动烧录已启用，新接入设备将自动烧录；当前日志设备需点击“重新烧录当前设备”。" : "自动烧录已关闭，继续仅日志检测。");
        await PollDevicesAsync();
    }

    private static async Task PlayCompletionSoundAsync()
    {
        SystemSounds.Asterisk.Play();
        await Task.Delay(420);
        SystemSounds.Asterisk.Play();
        await Task.Delay(420);
        SystemSounds.Beep.Play();
    }

    private void OpenLogButton_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            Directory.CreateDirectory(logDirectory);
            Process.Start(new ProcessStartInfo("explorer.exe", logDirectory) { UseShellExecute = true });
        }
        catch (Exception exception)
        {
            SetStatus("无法打开日志目录：" + exception.Message, ErrorBrush);
        }
    }

    private void MainWindow_Closing(object? sender, System.ComponentModel.CancelEventArgs e)
    {
        if (isBusy)
        {
            MessageBox.Show(this, "固件正在烧录，当前不能关闭软件或拔出设备。", "正在烧录", MessageBoxButton.OK, MessageBoxImage.Warning);
            e.Cancel = true;
            return;
        }
        deviceTimer.Stop();
        drainTimer.Stop();
        isClosing = true;
        EndMonitor("软件已关闭");
    }
}
