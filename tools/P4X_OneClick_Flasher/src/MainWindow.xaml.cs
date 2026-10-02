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
    private readonly ConcurrentQueue<(string Text, Brush? Brush)> deviceLines = new();
    private readonly Dictionary<string, DateTime> handledDevices = new(StringComparer.OrdinalIgnoreCase);
    private readonly string logDirectory;
    private readonly BurnService? burnService;

    private IReadOnlyList<EspDevice> lastDevices = Array.Empty<EspDevice>();
    private bool payloadReady;
    private bool polling;
    private bool isBusy;
    private bool autoBurnEnabled = true;
    private int okCount;
    private int failCount;

    private string? monitorMac;
    private SerialMonitor? monitor;
    private StreamWriter? deviceLogWriter;
    private string? deviceLogPath;
    private bool monitorOpenErrorShown;

    public MainWindow()
    {
        InitializeComponent();
        logDirectory = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData),
            "P4XOneClickFlasher",
            "logs");

        LoadFirmwareInfo();
        try
        {
            burnService = new BurnService(AppContext.BaseDirectory, logDirectory);
        }
        catch (Exception exception)
        {
            AppendBurnLog("固件包加载失败：" + exception.Message);
        }

        deviceTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(700) };
        deviceTimer.Tick += async (_, _) => await PollDevicesAsync();
        drainTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(100) };
        drainTimer.Tick += (_, _) => DrainDeviceLines();

        Loaded += async (_, _) =>
        {
            await VerifyPayloadAsync();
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
        if (File.Exists(infoPath))
        {
            foreach (string rawLine in File.ReadAllLines(infoPath, Encoding.UTF8))
            {
                int separator = rawLine.IndexOf('=');
                if (separator > 0) info[rawLine[..separator].Trim()] = rawLine[(separator + 1)..].Trim();
            }
        }

        FirmwareTargetText.Text = info.GetValueOrDefault("Target", "ESP32-P4X AIBox");
        FirmwareVersionText.Text =
            $"版本 {info.GetValueOrDefault("Version", "未知")}  ·  IDF {info.GetValueOrDefault("IdfVersion", "未知")}\n" +
            $"打包 {info.GetValueOrDefault("BuildTime", "未知")}";
    }

    private async Task VerifyPayloadAsync()
    {
        if (burnService is null)
        {
            SetStatus("固件包不完整，无法烧录，请重新解压整个压缩包", ErrorBrush);
            return;
        }
        SetStatus("正在校验固件包……", AccentBrush);
        try
        {
            await Task.Run(burnService.VerifyPayload);
            payloadReady = true;
            long totalKb = burnService.Layout.TotalBytes / 1024;
            AppendBurnLog($"固件包 SHA256 校验通过：{burnService.Layout.Segments.Count} 个分段，共 {totalKb} KB。");
            foreach (FlashSegment segment in burnService.Layout.Segments)
            {
                AppendBurnLog($"  0x{segment.Offset:X6}  {segment.FileName}  ({segment.Size / 1024} KB)");
            }
            AppendBurnLog("自动烧录已启用，等待设备接入。");
        }
        catch (Exception exception)
        {
            SetStatus("固件包校验失败：" + exception.Message, ErrorBrush);
            AppendBurnLog("固件包校验失败，已禁止烧录：" + exception.Message);
        }
    }

    private async Task PollDevicesAsync()
    {
        if (polling || isBusy) return;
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
                if (payloadReady && autoBurnEnabled)
                {
                    AppendBurnLog($"检测到新设备 {candidate.PortName}（{candidate.Mac}），自动开始烧录。");
                    await BurnAsync(candidate);
                    return;
                }
                if (payloadReady)
                {
                    SetStatus($"检测到新设备 {candidate.PortName}，自动烧录已暂停", WarningBrush);
                }
                return;
            }

            if (!payloadReady) return;
            if (monitor is not null)
            {
                SetStatus($"烧录完成，正在显示 {monitor.PortName} 日志。拔出后接入下一台", SuccessBrush);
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
                SetStatus(autoBurnEnabled ? "等待设备接入" : "等待设备接入（自动烧录已暂停）", autoBurnEnabled ? AccentBrush : WarningBrush);
            }
        }
        finally
        {
            polling = false;
        }
    }

    private async Task BurnAsync(EspDevice device)
    {
        if (burnService is null || isBusy) return;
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
            await Task.Run(burnService.VerifyPayload);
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
            result = new BurnResult { Success = false, Message = "固件包校验失败：" + exception.Message };
        }

        handledDevices[device.Mac] = DateTime.Now;
        BurnProgressBar.IsIndeterminate = false;
        BurnProgressBar.Value = result.Success ? 100 : 0;
        AppendRecord(device, result);

        if (result.Success)
        {
            okCount++;
            SetStatus($"烧录成功（{result.Duration.TotalSeconds:0.0} 秒），正在打开设备日志……", SuccessBrush);
            LogHintText.Text = "完成";
            AppendBurnLog($"烧录成功，用时 {result.Duration.TotalSeconds:0.0} 秒。完整记录：{result.LogPath}");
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
            AppendBurnLog("无法创建设备日志文件：" + exception.Message);
        }
        MonitorHintText.Text = "等待串口重新枚举";
        EnqueueSystemLine($"—— 设备 {device.Mac} 烧录完成，等待串口重新连接 ——");
    }

    private void TryOpenMonitor(EspDevice device)
    {
        try
        {
            SerialMonitor opened = SerialMonitor.Open(device.PortName, MonitorBaud);
            opened.LineReceived += line => deviceLines.Enqueue((line, null));
            opened.Disconnected += () => Dispatcher.BeginInvoke(() => OnMonitorDisconnected(opened));
            monitor = opened;
            monitorOpenErrorShown = false;
            MonitorHintText.Text = $"{device.PortName} · {MonitorBaud}";
            EnqueueSystemLine($"—— 已连接 {device.PortName}，开始接收设备日志 ——");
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
        if (monitorMac is not null && reason is not null)
        {
            EnqueueSystemLine($"—— {reason}，日志已保存 ——");
        }
        DrainDeviceLines();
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

    private void DrainDeviceLines()
    {
        if (deviceLines.IsEmpty) return;
        FlowDocument document = DeviceLogBox.Document;
        int processed = 0;
        while (processed < 400 && deviceLines.TryDequeue(out (string Text, Brush? Brush) item))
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
        while (deviceLines.TryDequeue(out _)) { }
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
                Csv(result.Message),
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
        ReburnButton.IsEnabled = enabled;
        AutoModeButton.IsEnabled = enabled;
    }

    private void AppendBurnLog(string text)
    {
        if (string.IsNullOrWhiteSpace(text)) return;
        BurnLogTextBox.AppendText($"[{DateTime.Now:HH:mm:ss}] {text}{Environment.NewLine}");
        BurnLogTextBox.ScrollToEnd();
    }

    private async void ReburnButton_Click(object sender, RoutedEventArgs e)
    {
        if (isBusy || !payloadReady) return;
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
        EnqueueSystemLine("—— 手动复位设备 ——");
        monitor.ResetChip();
    }

    private void ClearLogButton_Click(object sender, RoutedEventArgs e)
    {
        BurnLogTextBox.Clear();
        ClearDeviceLog();
    }

    private async void AutoModeButton_Click(object sender, RoutedEventArgs e)
    {
        if (isBusy) return;
        autoBurnEnabled = !autoBurnEnabled;
        AutoModeButton.Content = autoBurnEnabled ? "暂停自动烧录" : "启用自动烧录";
        AutoModeText.Text = autoBurnEnabled ? "自动烧录已启用" : "自动烧录已暂停";
        AutoModeText.Foreground = autoBurnEnabled ? SuccessBrush : WarningBrush;
        LogHintText.Text = autoBurnEnabled ? "自动监测中" : "自动烧录已暂停";
        AppendBurnLog(autoBurnEnabled ? "自动烧录已启用。" : "自动烧录已暂停。");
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
        EndMonitor("软件已关闭");
    }
}
