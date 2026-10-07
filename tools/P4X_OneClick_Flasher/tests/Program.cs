// -*- coding: utf-8 -*-
using System.Collections.Concurrent;
using System.IO;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Windows.Media;
using Microsoft.Win32.SafeHandles;
using P4XOneClickFlasher;

internal static class RegressionTests
{
    private static readonly UTF8Encoding Utf8 = new(false);
    private static readonly BindingFlags InstanceFields = BindingFlags.Instance | BindingFlags.NonPublic;
    private static int passed;

    [STAThread]
    public static int Main(string[] args)
    {
        if (args.Contains("--chip")) return SimulateEsptool(args);
        try
        {
            RunBurnTestsAsync().GetAwaiter().GetResult();
            TestDeviceLog();
            TestSerialTail();
            TestHardwareAcceptance();
            TestLogOnlyWorkflow();
            Console.WriteLine($"回归验证通过：{passed} 项，未访问串口或烧录设备。");
            return 0;
        }
        catch (Exception exception)
        {
            Console.Error.WriteLine("回归验证失败：" + exception);
            return 1;
        }
    }

    private static int SimulateEsptool(string[] args)
    {
        File.WriteAllLines("模拟参数.txt", args, Utf8);
        if (File.Exists("模拟失败.txt"))
        {
            Console.WriteLine("模拟烧录失败");
            return 2;
        }
        int segments = File.ReadAllLines("flash_layout.ini", Utf8).Count(line => line.StartsWith("Segment="));
        for (int i = 0; i < segments; i++) Console.WriteLine("Hash of data verified");
        return 0;
    }

    private static async Task RunBurnTestsAsync()
    {
        string root = Path.Combine(Path.GetTempPath(), "P4X烧录回归_" + Guid.NewGuid().ToString("N"));
        string payload = Path.Combine(root, "payload");
        Directory.CreateDirectory(payload);
        foreach (string source in Directory.GetFiles(AppContext.BaseDirectory))
        {
            if (Path.GetExtension(source) is ".exe" or ".dll" or ".json")
                File.Copy(source, Path.Combine(payload, Path.GetFileName(source)));
        }
        string executable = Path.GetFileNameWithoutExtension(typeof(RegressionTests).Assembly.Location) + ".exe";
        File.Copy(Path.Combine(AppContext.BaseDirectory, executable), Path.Combine(payload, "esptool.exe"));
        File.WriteAllBytes(Path.Combine(payload, "app.bin"), new byte[32]);
        void SavePackage(string address, bool extra = false)
        {
            string layout = "Chip=esp32p4\nSegment=" + address + ",app.bin\n";
            if (extra)
            {
                File.WriteAllBytes(Path.Combine(payload, "extra.bin"), new byte[16]);
                layout += "Segment=0x30000,extra.bin\n";
            }
            File.WriteAllText(Path.Combine(payload, "flash_layout.ini"), layout, Utf8);
            string[] names = extra
                ? ["app.bin", "extra.bin", "esptool.exe", "flash_layout.ini"]
                : ["app.bin", "esptool.exe", "flash_layout.ini"];
            File.WriteAllLines(Path.Combine(payload, "payload.sha256"), names.Select(name =>
                Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(Path.Combine(payload, name)))) + " *" + name), Utf8);
        }

        SavePackage("0x10000");
        var service = new BurnService(root, Path.Combine(root, "日志"));
        var device = new EspDevice("00:11:22:33:44:55", "模拟串口");
        var log = new ImmediateProgress<string>(_ => { });
        var percent = new ImmediateProgress<double>(_ => { });
        BurnResult normal = await service.RunAsync(device, log, percent);
        Check(normal.Success && File.Exists(normal.LogPath) && normal.LogError.Length == 0, "正常烧录与日志保存");

        SavePackage("0x20000", extra: true);
        BurnResult replaced = await service.RunAsync(device, log, percent);
        string[] actual = File.ReadAllLines(Path.Combine(payload, "模拟参数.txt"), Utf8);
        Check(replaced.Success && actual.Contains("0x20000") && actual.Contains("0x30000") &&
            !actual.Contains("0x10000") && service.Layout.Segments.Count == 2 && service.Layout.TotalBytes == 48,
            "替换包后使用新地址、分段和长度");

        File.WriteAllText(Path.Combine(payload, "模拟参数.txt"), "未执行", Utf8);
        File.AppendAllText(Path.Combine(payload, "flash_layout.ini"), "Baud=12345\n", Utf8);
        BurnResult corrupt = await service.RunAsync(device, log, percent);
        Check(!corrupt.Success && corrupt.Message.Contains("校验") &&
            File.ReadAllText(Path.Combine(payload, "模拟参数.txt"), Utf8) == "未执行", "布局校验失败禁止执行");

        SavePackage("0x20000", extra: true);
        File.WriteAllBytes(Path.Combine(payload, "extra.bin"), new byte[17]);
        BurnResult corruptSegment = await service.RunAsync(device, log, percent);
        Check(!corruptSegment.Success && File.ReadAllText(Path.Combine(payload, "模拟参数.txt"), Utf8) == "未执行",
            "新增分段校验失败禁止执行");

        SavePackage("0x20000", extra: true);
        string blockedDirectory = Path.Combine(root, "日志目录被文件占用");
        File.WriteAllText(blockedDirectory, "目录创建必定失败", Utf8);
        var blocked = new BurnService(root, blockedDirectory);
        BurnResult savedFailure = await blocked.RunAsync(device, log, percent);
        Check(savedFailure.Success && savedFailure.Message == "烧录成功" && savedFailure.LogPath.Length == 0 &&
            savedFailure.LogError.Contains("保存烧录日志失败"), "日志保存失败保留成功结果并单独报告");

        File.WriteAllText(Path.Combine(payload, "模拟失败.txt"), "退出码为2", Utf8);
        BurnResult burnFailure = await blocked.RunAsync(device, log, percent);
        Check(!burnFailure.Success && burnFailure.Message.Contains("退出码 2") && burnFailure.LogError.Length > 0,
            "烧录与日志同时失败时保留真实烧录原因");
    }

    private static void TestDeviceLog()
    {
        var app = new App();
        app.InitializeComponent();
        var window = new MainWindow();
        var queue = (ConcurrentQueue<(string Text, Brush? Brush)>)Field("deviceLines").GetValue(window)!;
        string path = Path.Combine(Path.GetTempPath(), "P4X日志回归_" + Guid.NewGuid().ToString("N") + ".txt");
        Field("deviceLogWriter").SetValue(window, new StreamWriter(path, false, Utf8) { AutoFlush = true });
        for (int i = 0; i < 1000; i++) queue.Enqueue(("积压日志 " + i, null));
        Invoke(window, "EndMonitor", [null]);
        Check(queue.IsEmpty && File.ReadAllLines(path, Utf8).Length == 1000, "结束监控保存全部1000条积压日志");

        Field("deviceLogWriter").SetValue(window, new StreamWriter(path, true, Utf8) { AutoFlush = true });
        for (int i = 0; i < 600; i++) queue.Enqueue(("清屏前日志 " + i, null));
        Invoke(window, "ClearDeviceLog", null);
        Invoke(window, "EndMonitor", [null]);
        Check(queue.IsEmpty && File.ReadAllLines(path, Utf8).Length == 1600, "清空界面前保存全部待写日志");
    }

    private static void TestSerialTail()
    {
        // 无效句柄只触发本地读取失败，不打开任何真实串口。
        var constructor = typeof(SerialMonitor).GetConstructor(InstanceFields, null, [typeof(string), typeof(SafeFileHandle)], null)!;
        var monitor = (SerialMonitor)constructor.Invoke(["模拟串口", new SafeFileHandle(IntPtr.Zero, false)]);
        var lines = new List<string>();
        monitor.LineReceived += lines.Add;
        ((StringBuilder)typeof(SerialMonitor).GetField("pending", InstanceFields)!.GetValue(monitor)!).Append("没有换行的尾部日志");
        monitor.Start();
        monitor.Dispose();
        Thread thread = (Thread)typeof(SerialMonitor).GetField("readThread", InstanceFields)!.GetValue(monitor)!;
        Check(!thread.IsAlive && lines.SequenceEqual(["没有换行的尾部日志"]), "停止读取后保存尾行且线程已退出");
        monitor.Dispose();
    }

    private static void TestHardwareAcceptance()
    {
        DateTimeOffset start = new(2026, 10, 3, 12, 0, 0, TimeSpan.FromHours(8));
        HardwareAcceptance NewSession() => new("00:11:22:33:44:55", "模拟串口", start);
        void Feed(HardwareAcceptance session, string tag, string body, string level = "I", int seconds = 1) =>
            session.Observe($"{level} (1234) {tag}: {body}", start.AddSeconds(seconds));
        void Boot(HardwareAcceptance session) => Feed(session, "P4_HOST_WIFI", "P4 Hosted WiFi 扫描 Host 启动，匹配 C5 ESP-Hosted 2.12.9");
        void GoodLogs(HardwareAcceptance session, bool includeMotion = true)
        {
            Boot(session);
            Feed(session, "P4_HOST_WIFI", "ESP-Hosted SDIO 链路初始化完成");
            Feed(session, "P4_HOST_WIFI", "P4 Hosted WiFi 已启动，C5 已响应 Req_WifiStart");
            Feed(session, "P4_HOST_WIFI", "扫描完成：共发现 10 个热点，最多显示 10 个");
            Feed(session, "SD扫描器", "✅ 文件系统挂载成功");
            Feed(session, "SD扫描器", "✅ 扫描完成！共发现 1 个文件，1 个目录");
            Feed(session, "SC7A20", "✅ 在 0x19 找到 SC7A20，WHO_AM_I=0x11");
            if (includeMotion)
            {
                Feed(session, "SC7_INT", "事件 #1：来源=GPIO中断，GPIO=32，INT1_SRC=0x42，触发电平=1，清除后电平=0");
                Feed(session, "SC7_INT", "事件 #2：来源=GPIO中断，GPIO=32，INT1_SRC=0x48，触发电平=1，清除后电平=0");
            }
            for (int i = 0; i < 3; i++) Feed(session, "SC7A20", "X=     3 mg  Y=   -12 mg  Z=  1002 mg  |a|=1.00 g", seconds: i + 2);
            Feed(session, "PMU", "🔧 AXP2101 芯片 ID: 0x4A");
            Feed(session, "PMU", "AXP2101 中断测试就绪：AXP_IRQ=IO6 当前电平=1");
            Feed(session, "PMU", "中断 #1：INTSTS=0x000010 → 按键短按（IRQ 脚=0，来源=GPIO中断）");
            Feed(session, "PMU", "清除后 AXP_IRQ=1");
            Feed(session, "P4_HOST_WIFI", "AXS15260D 6.2 寸屏幕初始化成功并开启背光");
            Feed(session, "ES8389_SOUND", "ES8389 音频初始化完成（BCLK=1）");
            Feed(session, "ES8389_SOUND", "开机提示音播放完成");
            Feed(session, "P4_HOST_WIFI", "USB 副屏服务已就绪（PC 识别扩展屏/HID触摸/MSC U盘）");
            Feed(session, "usb_screen_usb", "USB 设备已挂载");
            Feed(session, "app_vendor", "USB接收统计：完整帧=10.8帧/秒，丢弃=5，超时=0");
            Feed(session, "usb_screen_lcd", "副屏提交统计：7.3帧/秒，解码丢帧=8，解码失败=0，显示失败=0");
            Feed(session, "usb_screen_touch", "触摸已接入 HID（AXS15260D）");
            Feed(session, "usb_screen_touch", "触摸按下：面板(123,456)");
            Feed(session, "usb_screen_touch", "触摸抬起");
            Feed(session, "usb_screen_assets", "assets 块设备已由 MSC 独占：扇区数=16256");
        }

        var roundPanel = NewSession();
        Boot(roundPanel);
        Feed(roundPanel, "P4_HOST_WIFI", "ST7701 2.8 寸屏幕初始化成功并开启背光");
        Feed(roundPanel, "usb_screen_touch", "触摸已接入 HID（ST7701 2.8 寸，带防抖滤波）");
        Feed(roundPanel, "usb_screen_touch", "触摸按下：面板(123,234)");
        Feed(roundPanel, "usb_screen_touch", "触摸抬起");
        Check(roundPanel["lcd"].State == CheckState.Passed && roundPanel["touch"].State == CheckState.Passed,
            "2.8 寸 ST7701 初始化及 CST826 触摸闭环识别");
        Feed(roundPanel, "st7701_lcd", "下发 ST7701 初始化序列失败", "E");
        Feed(roundPanel, "cst826_touch", "读取 CST826 芯片 ID 失败", "E");
        Check(roundPanel["lcd"].State == CheckState.Failed && roundPanel["touch"].State == CheckState.Failed,
            "ST7701 和 CST826 错误阻止验收通过");

        var staticIrq = NewSession();
        Boot(staticIrq);
        Feed(staticIrq, "SC7_INT", "事件 #1：来源=GPIO中断，GPIO=32，INT1_SRC=0x55，触发电平=1，清除后电平=0");
        Feed(staticIrq, "SC7_INT", "事件 #2：来源=GPIO中断，GPIO=32，INT1_SRC=0x55，触发电平=1，清除后电平=0");
        Check(staticIrq["sensor_irq"].State != CheckState.Passed && staticIrq["sensor_irq"].Detail.Contains("静止低事件"),
            "静止连续 0x55 低事件不能误判运动中断通过");

        var touchDisconnected = NewSession();
        GoodLogs(touchDisconnected);
        Feed(touchDisconnected, "usb_screen_touch", "触摸读取持续失败：已解除按下状态或保持空闲，等待通信恢复，原因=ESP_ERR_TIMEOUT", "W");
        Feed(touchDisconnected, "usb_screen_touch", "触摸按下：面板(100,200)");
        Feed(touchDisconnected, "usb_screen_touch", "触摸抬起");
        Check(touchDisconnected["touch"].State == CheckState.Failed,
            "触摸空闲通信掉线保持失败，后续事件不能覆盖");

        var writeFailed = NewSession();
        GoodLogs(writeFailed);
        Feed(writeFailed, "ES8389_SOUND", "写入开机提示音失败：-1", "E");
        Feed(writeFailed, "ES8389_SOUND", "开机提示音播放完成");
        Check(writeFailed["audio"].State == CheckState.Failed, "提示音写入失败不能被播放完成日志覆盖");

        var empty = NewSession();
        Check(!empty.Confirm("hear", true, start), "无日志时人工通过被禁止");
        empty.Finish(start.AddSeconds(60));
        Check(empty.Result == "超时未确认" && empty.Items.All(i => i.State != CheckState.Passed), "空日志不判为硬件通过");

        var beforeBoot = NewSession();
        Feed(beforeBoot, "P4_HOST_WIFI", "ESP-Hosted SDIO 链路初始化完成");
        Feed(beforeBoot, "ES8389_SOUND", "开机提示音播放完成");
        Check(beforeBoot.Items.All(i => i.State != CheckState.Passed), "忽略缺少本次启动标记的旧日志");
        beforeBoot.Observe("I (1) P4_HOST_WIFI: P4 Hosted WiFi 扫描 Host 启动", start.AddSeconds(-1));
        Check(beforeBoot["boot"].State == CheckState.Waiting, "忽略验收开始前的启动日志");
        var ssidText = NewSession();
        Boot(ssidText);
        Feed(ssidText, "P4_HOST_WIFI", "Guru Meditation Error            -40 6 WPA2 00:11:22:33:44:55");
        Check(ssidText["runtime"].State == CheckState.Waiting, "热点名称中的崩溃字样不能冒充系统异常");
        ssidText.Observe("abort() was called at PC 0x40000000 on core 0", start.AddSeconds(2));
        Check(ssidText["runtime"].State == CheckState.Failed, "原始abort日志会触发运行失败");

        foreach (string source in new[] { "", "，来源=兜底轮询", "，来源=GPIO中断" })
        {
            var irq = new HardwareAcceptance("测试设备", "模拟串口", start, requireBootMarker: false);
            Feed(irq, "PMU", "中断 #1：INTSTS=0x000010 → 按键短按（IRQ 脚=0" + source + "）");
            Feed(irq, "PMU", "清除后 AXP_IRQ=1");
            Check((irq["irq"].State == CheckState.Passed) == source.Contains("GPIO中断"),
                "AXP_IRQ 仅真实 GPIO 中断及低高电平闭环通过：" + source);
        }
        var stuckIrq = NewSession();
        Boot(stuckIrq);
        Feed(stuckIrq, "PMU", "中断 #1：INTSTS=0x000010 → 按键短按（IRQ 脚=0，来源=GPIO中断）");
        Feed(stuckIrq, "PMU", "清除后 AXP_IRQ=0");
        Feed(stuckIrq, "PMU", "清除后 AXP_IRQ=1");
        Check(stuckIrq["irq"].State == CheckState.Failed, "AXP_IRQ 清除后仍低保持失败，后来的高电平不能补成通过");
        var highIrq = NewSession();
        Boot(highIrq);
        Feed(highIrq, "PMU", "中断 #1：INTSTS=0x000010 → 按键短按（IRQ 脚=1，来源=GPIO中断）");
        Feed(highIrq, "PMU", "清除后 AXP_IRQ=1");
        Check(highIrq["irq"].State != CheckState.Passed, "AXP_IRQ 缺少触发低电平不能通过");

        var zeroIrq = NewSession();
        Boot(zeroIrq);
        Feed(zeroIrq, "PMU", "中断 #1：INTSTS=0x000000 → 按键短按（IRQ 脚=0，来源=GPIO中断）");
        Feed(zeroIrq, "PMU", "清除后 AXP_IRQ=1");
        Check(zeroIrq["irq"].State != CheckState.Passed, "AXP_IRQ 零中断状态不能通过");
        var staleIrq = NewSession();
        Boot(staleIrq);
        Feed(staleIrq, "PMU", "中断 #1：INTSTS=0x000010 → 按键短按（IRQ 脚=0，来源=GPIO中断）");
        Feed(staleIrq, "PMU", "清除后 AXP_IRQ=1", seconds: 5);
        Check(staleIrq["irq"].State != CheckState.Passed, "AXP_IRQ 延迟的恢复电平不能拼接旧按键事件");
        Feed(staleIrq, "PMU", "中断 #1：INTSTS=0x000010 → 按键短按（IRQ 脚=0，来源=GPIO中断）", seconds: 6);
        Feed(staleIrq, "PMU", "清除后 AXP_IRQ=1", seconds: 6);
        Check(staleIrq["irq"].State != CheckState.Passed, "AXP_IRQ 重复事件号不能补成通过");
        Feed(staleIrq, "PMU", "中断 #2：INTSTS=0x000010 → 按键短按（IRQ 脚=0，来源=GPIO中断）", seconds: 7);
        Feed(staleIrq, "PMU", "清除后 AXP_IRQ=1", seconds: 7);
        Check(staleIrq["irq"].State == CheckState.Passed, "AXP_IRQ 新的独立按键事件可以重新确认");
        var errorIrq = NewSession();
        Boot(errorIrq);
        Feed(errorIrq, "PMU", "中断 #1：INTSTS=0x000010 → 按键短按（IRQ 脚=0，来源=GPIO中断）");
        Feed(errorIrq, "PMU", "寄存器读取失败", "E");
        Feed(errorIrq, "PMU", "清除后 AXP_IRQ=1");
        Check(errorIrq["irq"].State != CheckState.Passed, "AXP_IRQ 读取错误后不能沿用待确认事件");
        var clearFailedIrq = NewSession();
        Boot(clearFailedIrq);
        Feed(clearFailedIrq, "PMU", "中断 #1：INTSTS=0x000010 → 按键短按（IRQ 脚=0，来源=GPIO中断）");
        Feed(clearFailedIrq, "PMU", "清除 AXP 中断状态失败，本轮不生成电平恢复证据：ESP_ERR_TIMEOUT", "E");
        Feed(clearFailedIrq, "PMU", "清除后 AXP_IRQ=1");
        Check(clearFailedIrq["pmu"].State == CheckState.Failed && clearFailedIrq["irq"].State != CheckState.Passed,
            "AXP 状态清除失败后不能补接恢复电平判为通过");

        const string validMotion = "：来源=GPIO中断，GPIO=32，INT1_SRC=0x42，触发电平=1，清除后电平=0";
        var progressMotion = NewSession();
        GoodLogs(progressMotion, includeMotion: false);
        Feed(progressMotion, "SC7_INT", "中断测试就绪：INT1 -> IO32，高有效；请晃动后停稳，重复两次");
        Check(progressMotion["sensor_irq"].Detail.Contains("0/2"), "SC7_INT 就绪日志显示零次有效中断");
        Feed(progressMotion, "SC7_INT", "事件 #1" + validMotion.Replace("GPIO中断", "轮询"));
        Check(progressMotion["sensor_irq"].Detail.Contains("轮询"), "SC7_INT 轮询日志给出具体缺证据原因");
        Feed(progressMotion, "SC7_INT", "事件 #2" + validMotion);
        Check(progressMotion["sensor_irq"].Detail.Contains("1/2"), "SC7_INT 后续真实事件更新有效进度");
        progressMotion.Finish(start.AddSeconds(60));
        Check(progressMotion.Result == "证据不全", "SC7_INT 一次有效事件的总体结果明确为证据不全");
        var oldMotion = NewSession();
        GoodLogs(oldMotion, includeMotion: false);
        oldMotion.Finish(start.AddSeconds(60));
        Check(oldMotion["sensor_irq"].State == CheckState.TimedOut && oldMotion["sensor_irq"].Detail.Contains("更新"),
            "SC7_INT 缺少日志时明确提示更新固件与实际操作");
        var motion = new HardwareAcceptance("测试设备", "模拟串口", start, requireBootMarker: false);
        Feed(motion, "SC7_INT", "事件 #1" + validMotion);
        Feed(motion, "SC7_INT", "事件 #1" + validMotion);
        Check(motion["sensor_irq"].State == CheckState.Unconfirmed, "SC7_INT 单次事件或重复日志不能通过");
        Feed(motion, "SC7_INT", "事件 #2" + validMotion);
        Check(motion["sensor_irq"].State == CheckState.Passed, "SC7_INT 无启动日志时两次独立有效事件可通过");
        foreach (string invalid in new[] {
            validMotion.Replace("GPIO中断", "轮询"), validMotion.Replace("GPIO=32", "GPIO=27"),
            validMotion.Replace("0x42", "0x02"), validMotion.Replace("0x42", "0x40"),
            validMotion.Replace("0x42", "0xFF"), validMotion.Replace("触发电平=1", "触发电平=0"),
            validMotion.Replace("清除后电平=0", "清除后电平=1") })
        {
            var invalidMotion = NewSession();
            Boot(invalidMotion);
            Feed(invalidMotion, "SC7_INT", "事件 #1" + invalid);
            Feed(invalidMotion, "SC7_INT", "事件 #2" + invalid);
            Check(invalidMotion["sensor_irq"].State != CheckState.Passed, "SC7_INT 拒绝不完整事件" + invalid);
        }
        Feed(motion, "SC7_INT", "读取并清除中断状态失败", "E");
        Feed(motion, "SC7_INT", "事件 #3" + validMotion);
        Check(motion["sensor_irq"].State == CheckState.Failed, "SC7_INT 错误只归属中断项目且失败保持");
        Check(motion["sensor"].State != CheckState.Failed, "SC7_INT 故障不冒充三轴采样故障");
        var motionBoot = NewSession();
        Feed(motionBoot, "SC7_INT", "事件 #1" + validMotion);
        Boot(motionBoot);
        Feed(motionBoot, "SC7_INT", "事件 #2" + validMotion);
        Check(motionBoot["sensor_irq"].State != CheckState.Passed, "SC7_INT 丢弃本次启动之前的事件");
        Boot(motionBoot);
        Feed(motionBoot, "SC7_INT", "事件 #1" + validMotion);
        Check(motionBoot["sensor_irq"].State != CheckState.Passed, "SC7_INT 重启后不能拼接旧事件");
        Feed(motionBoot, "SC7_INT", "事件 #2" + validMotion, seconds: 61);
        Check(motionBoot["sensor_irq"].State != CheckState.Passed, "SC7_INT 截止后事件不能补成通过");

        var good = NewSession();
        GoodLogs(good);
        Feed(good, "i2s_common", "i2s_channel_disable(1262): the channel has not been enabled yet", "E");
        Feed(good, "gpio", "gpio_install_isr_service(534): GPIO isr service already installed", "E");
        Check(good["frames"].State == CheckState.Passed && good["runtime"].State == CheckState.Waiting && good.Notes.Count == 2,
            "正常丢帧统计和两条兼容日志不会误判失败");
        good.Finish(start.AddSeconds(60));
        Check(good.Result == "待人工确认" && good.Items.Count(i => i.State == CheckState.Passed) == 15,
            "完整日志通过15项自动检查，保留4项人工确认");
        foreach (string id in new[] { "view", "hear", "accuracy", "storage" }) Check(good.Confirm(id, true, start.AddSeconds(61)), "人工确认：" + id);
        Check(good.Result == "全部通过", "自动检查与人工确认齐全后才全部通过");

        var noWifi = NewSession();
        Boot(noWifi);
        Feed(noWifi, "P4_HOST_WIFI", "P4 Hosted WiFi 已启动，C5 已响应 Req_WifiStart");
        Feed(noWifi, "P4_HOST_WIFI", "扫描完成：共发现 0 个热点");
        noWifi.Finish(start.AddSeconds(60));
        Check(noWifi["wifi"].State == CheckState.Review && !noWifi.Confirm("wifi", true, start.AddSeconds(61)),
            "没有热点时不宣称RF通过，也不能用人工按钮绕过");

        var failed = NewSession();
        GoodLogs(failed);
        Feed(failed, "usb_screen_lcd", "副屏提交统计：7.3帧/秒，解码失败=0，显示失败=2");
        Feed(failed, "SD扫描器", "初始化SD卡失败 (ESP_ERR_TIMEOUT)", "E");
        Feed(failed, "SD扫描器", "✅ 文件系统挂载成功");
        Feed(failed, "SD扫描器", "✅ 扫描完成！共发现 1 个文件，1 个目录");
        failed.Finish(start.AddSeconds(60));
        Check(failed.Result == "失败" && failed["sd"].State == CheckState.Failed && failed["frames"].State == CheckState.Failed &&
            !failed.Confirm("view", true, start.AddSeconds(61)), "非零显示错误和SD错误保持失败，不能被后续成功覆盖");

        var review = NewSession();
        GoodLogs(review);
        Feed(review, "未知模块", "待复核的底层错误", "E");
        Check(review["runtime"].State == CheckState.Review && review.Confirm("runtime", true, start.AddSeconds(10)),
            "未知错误必须经人工复核");
        Feed(review, "未知模块", "新的底层错误", "E");
        Check(review["runtime"].State == CheckState.Review, "复核之后出现新的错误会再次要求确认");
        review.Observe("Guru Meditation Error: Core 0 panic'ed", start.AddSeconds(11));
        Check(review["runtime"].State == CheckState.Failed && !review.Confirm("runtime", true, start.AddSeconds(12)),
            "崩溃错误不可被人工通过覆盖");

        var reboot = NewSession();
        GoodLogs(reboot);
        reboot.Confirm("hear", true, start.AddSeconds(10));
        Boot(reboot);
        Check(reboot["runtime"].State == CheckState.Failed && reboot["hear"].State == CheckState.Review &&
            reboot["c5"].State == CheckState.Waiting, "重复启动清除旧证据与人工确认，不能跨启动拼接合格结果");

        var late = NewSession();
        Boot(late);
        Feed(late, "P4_HOST_WIFI", "屏幕初始化成功并开启背光", seconds: 61);
        Check(late.AutomaticFinished && late["lcd"].State == CheckState.TimedOut, "截止时间之后的日志不能补成通过");
        var interrupted = NewSession();
        GoodLogs(interrupted);
        interrupted.Interrupt("设备提前拔出", start.AddSeconds(5));
        Check(interrupted.Result == "未完成" && !interrupted.Confirm("view", true, start.AddSeconds(6)), "提前拔出保存未完成结果并禁用人工通过");
        Check(interrupted["runtime"].State == CheckState.Interrupted, "提前中断不能将稳定性观察判为通过");

        HardwareAcceptance LiveSession() => new("00:11:22:33:44:55", "模拟串口", start, requireBootMarker: false);
        var liveEmpty = LiveSession();
        liveEmpty.Finish(start.AddSeconds(60));
        Check(liveEmpty.Items.All(i => i.State != CheckState.Passed), "仅日志模式没有日志时不判为通过");
        var live = LiveSession();
        Feed(live, "app_vendor", "USB接收统计：完整帧=10.8帧/秒");
        Feed(live, "usb_screen_lcd", "副屏提交统计：7.3帧/秒，解码失败=0，显示失败=0");
        for (int i = 0; i < 3; i++) Feed(live, "SC7A20", "X=3 mg  Y=-12 mg  Z=1002 mg", seconds: i + 2);
        Feed(live, "usb_screen_touch", "触摸按下：面板(123,456)");
        Feed(live, "usb_screen_touch", "触摸抬起");
        Feed(live, "usb_screen_usb", "USB 设备已挂载");
        Check(live["frames"].State == CheckState.Passed && live["boot"].State == CheckState.Waiting,
            "仅日志模式无需启动标记也能检查当前副屏收帧与提交");
        Check(live["sensor"].State == CheckState.Unconfirmed && live["sensor"].Detail.Contains("三组") &&
            live["touch"].State == CheckState.Unconfirmed && live["usb"].State == CheckState.Unconfirmed,
            "动态采样、触摸和枚举有效时明确标记缺少初始化证据");
        Feed(live, "usb_screen", "USB 副屏已启动");
        Feed(live, "usb_screen_touch", "触摸已接入 HID（AXS15260D）");
        Feed(live, "SC7A20", "在 0x19 找到 SC7A20，WHO_AM_I=0x11");
        Check(live["usb"].State == CheckState.Passed && live["touch"].State == CheckState.Passed && live["sensor"].State == CheckState.Passed,
            "本轮补齐初始化证据后可通过对应项目");
        live.Finish(start.AddSeconds(60));
        Check(live["runtime"].State == CheckState.Passed && live["boot"].State == CheckState.TimedOut && live.Result != "全部通过",
            "仅日志模式只评估观察窗口，不虚构已错过的启动检查");
        var liveError = LiveSession();
        Feed(liveError, "SC7A20", "传感器读取失败", "E");
        Feed(liveError, "app_vendor", "USB接收统计：完整帧=10.8帧/秒");
        Feed(liveError, "usb_screen_lcd", "副屏提交统计：7.3帧/秒，显示失败=2");
        Check(liveError["sensor"].State == CheckState.Failed && liveError["frames"].State == CheckState.Failed,
            "仅日志模式缺少启动标记也能识别明确硬件失败");
        Feed(liveError, "未知模块", "需要复核", "E");
        Check(liveError["runtime"].State == CheckState.Review && liveError["runtime"].CanConfirm,
            "仅日志模式未归类错误需要复核");
        liveError.Observe("Guru Meditation Error: Core 0 panic'ed", start.AddSeconds(11));
        Check(liveError["runtime"].State == CheckState.Failed && !liveError.Confirm("runtime", true, start.AddSeconds(12)),
            "仅日志模式崩溃不可人工覆盖");
        var liveBoot = LiveSession();
        Feed(liveBoot, "app_vendor", "USB接收统计：完整帧=10.8帧/秒");
        Feed(liveBoot, "usb_screen_lcd", "副屏提交统计：7.3帧/秒");
        Boot(liveBoot);
        Check(liveBoot["boot"].State == CheckState.Passed && liveBoot["frames"].State == CheckState.Waiting,
            "日志检测捕获首次启动时清除启动前成功证据");
        Boot(liveBoot);
        Check(liveBoot["runtime"].State == CheckState.Failed, "仅日志模式也会识别重复启动");

        string reports = Path.Combine(Path.GetTempPath(), "P4X验收报告回归_" + Guid.NewGuid().ToString("N"));
        string reportPath = good.SaveReport(reports, "测试固件版本", "设备日志.txt");
        string json = File.ReadAllText(reportPath, Utf8);
        using var report = System.Text.Json.JsonDocument.Parse(json);
        Check(report.RootElement.GetProperty("结果").GetString() == "全部通过" &&
            report.RootElement.GetProperty("设备MAC").GetString() == good.Mac && report.RootElement.GetProperty("项目").GetArrayLength() == 19 &&
            json.Contains("屏幕画面与背光") && !json.Contains("\\u") && !File.ReadAllBytes(reportPath).Take(3).SequenceEqual(new byte[] { 239, 187, 191 }),
            "验收报告含MAC、中文状态、19项证据且为UTF-8无BOM");
        Console.WriteLine("示例验收报告：" + reportPath);

        var window = new MainWindow();
        Field("logDirectory").SetValue(window, reports);
        var nowSession = new HardwareAcceptance("00:11:22:33:44:55", "模拟串口", DateTimeOffset.Now.AddSeconds(-1));
        Field("acceptance").SetValue(window, nowSession);
        Field("acceptanceGeneration").SetValue(window, 2);
        var ingress = (ConcurrentQueue<(int Generation, string Text, DateTimeOffset ReceivedAt)>)Field("acceptanceLines").GetValue(window)!;
        ingress.Enqueue((1, "I (1234) P4_HOST_WIFI: P4 Hosted WiFi 扫描 Host 启动", DateTimeOffset.Now));
        ingress.Enqueue((2, "I (1234) P4_HOST_WIFI: ESP-Hosted SDIO 链路初始化完成", DateTimeOffset.Now));
        Invoke(window, "UpdateAcceptance", null);
        Check(nowSession["boot"].State == CheckState.Waiting && nowSession["c5"].State == CheckState.Waiting,
            "界面队列隔离旧验收会话，不能借用旧启动日志");
        ingress.Enqueue((2, "I (1234) P4_HOST_WIFI: P4 Hosted WiFi 扫描 Host 启动", DateTimeOffset.Now));
        ingress.Enqueue((2, "I (1234) P4_HOST_WIFI: ESP-Hosted SDIO 链路初始化完成", DateTimeOffset.Now));
        ingress.Enqueue((2, "I (1234) P4_HOST_WIFI: P4 Hosted WiFi 已启动，C5 已响应 Req_WifiStart", DateTimeOffset.Now));
        Invoke(window, "UpdateAcceptance", null);
        Check(nowSession["c5"].State == CheckState.Passed, "当前会话日志能驱动界面验收状态");
        Field("acceptance").SetValue(window, null);
        Field("acceptanceGeneration").SetValue(window, 0);
        Invoke(window, "StartMonitorSession", [new EspDevice("AA:BB:CC:DD:EE:FF", "模拟串口")]);
        Field("monitorWaitStartedAt").SetValue(window, DateTimeOffset.Now.AddSeconds(-61));
        Invoke(window, "UpdateAcceptance", null);
        var unavailable = (HardwareAcceptance)Field("acceptance").GetValue(window)!;
        Check(unavailable.Result == "未完成" && unavailable.Interruption.Contains("无法连接日志串口") &&
            Directory.GetFiles(reports, "硬件验收_*_AABBCCDDEEFF.json").Length == 1,
            "日志串口连接超时也保存未完成报告");
        Invoke(window, "EndMonitor", ["测试结束"]);
        string unavailableReportPath = (string)Field("acceptanceReportPath").GetValue(window)!;
        using var beforeEnd = System.Text.Json.JsonDocument.Parse(File.ReadAllText(unavailableReportPath, Utf8));
        string recordedLog = beforeEnd.RootElement.GetProperty("设备日志").GetString()!;
        Invoke(window, "EndMonitor", ["重复关闭"]);
        using var afterEnd = System.Text.Json.JsonDocument.Parse(File.ReadAllText(unavailableReportPath, Utf8));
        Check(recordedLog.Length > 0 && afterEnd.RootElement.GetProperty("设备日志").GetString() == recordedLog,
            "重复结束会话仍保留原设备日志路径");
        Field("acceptance").SetValue(window, good);
        Invoke(window, "RenderAcceptance", null);
        var grid = (System.Windows.Controls.DataGrid)typeof(MainWindow).GetField("AcceptanceGrid", InstanceFields | BindingFlags.Public)!.GetValue(window)!;
        grid.ItemsSource = good.Items;
        var root = (System.Windows.FrameworkElement)window.Content;
        root.Measure(new System.Windows.Size(1280, 940));
        root.Arrange(new System.Windows.Rect(0, 0, 1280, 940));
        root.UpdateLayout();
        var bitmap = new System.Windows.Media.Imaging.RenderTargetBitmap(1280, 940, 96, 96, PixelFormats.Pbgra32);
        bitmap.Render(root);
        var encoder = new System.Windows.Media.Imaging.PngBitmapEncoder();
        encoder.Frames.Add(System.Windows.Media.Imaging.BitmapFrame.Create(bitmap));
        string previewPath = Path.Combine(reports, "硬件验收界面.png");
        using (var preview = File.Create(previewPath)) encoder.Save(preview);
        Console.WriteLine("离线界面预览：" + previewPath);
    }

    private static void TestLogOnlyWorkflow()
    {
        string directory = Path.Combine(Path.GetTempPath(), "P4X日志模式回归_" + Guid.NewGuid().ToString("N"));
        var window = new MainWindow();
        Field("logDirectory").SetValue(window, directory);
        var autoSwitch = (System.Windows.Controls.CheckBox)window.FindName("AutoModeButton");
        var burnButton = (System.Windows.Controls.Button)window.FindName("ReburnButton");
        Check(!(bool)Field("autoBurnEnabled").GetValue(window)! && autoSwitch.IsChecked == false && !burnButton.IsEnabled,
            "软件默认关闭自动烧录且禁用手动烧录按钮");
        Check(Field("burnService").GetValue(window) is null && !(bool)Field("payloadReady").GetValue(window)!,
            "仅日志模式启动不依赖固件包或esptool");
        var device = new EspDevice("11:22:33:44:55:66", "模拟串口");
        var handleDetected = typeof(MainWindow).GetMethod("HandleDetectedDeviceAsync", InstanceFields)!;
        ((Task)handleDetected.Invoke(window, [device])!).GetAwaiter().GetResult();
        Check((string?)Field("monitorMac").GetValue(window) == device.Mac &&
            !(bool)Field("resetOnMonitorConnect").GetValue(window)! && !(bool)Field("monitorWasFlashed").GetValue(window)!,
            "新接入设备直接建立日志会话，不请求烧录或自动复位");
        var handled = (Dictionary<string, DateTime>)Field("handledDevices").GetValue(window)!;
        Check(handled.ContainsKey(device.Mac), "日志设备被标记已接入，打开烧录开关不会自动重烧当前设备");
        // 提供可加载的烧录服务，确保测试命中开关保护；不提供校验清单，误入也无法执行外部程序。
        string package = Path.Combine(directory, "保护验证包");
        string payload = Path.Combine(package, "payload");
        Directory.CreateDirectory(payload);
        File.WriteAllBytes(Path.Combine(payload, "app.bin"), new byte[32]);
        File.WriteAllText(Path.Combine(payload, "flash_layout.ini"), "Chip=esp32p4\nSegment=0x10000,app.bin\n", Utf8);
        Field("burnService").SetValue(window, new BurnService(package, directory));
        Field("payloadReady").SetValue(window, true);
        var burn = typeof(MainWindow).GetMethod("BurnAsync", InstanceFields)!;
        ((Task)burn.Invoke(window, [device])!).GetAwaiter().GetResult();
        Check(!(bool)Field("isBusy").GetValue(window)! && (string?)Field("monitorMac").GetValue(window) == device.Mac,
            "开关关闭时即使固件已就绪也禁止进入烧录流程");
        Field("payloadReady").SetValue(window, false);
        var constructor = typeof(SerialMonitor).GetConstructor(InstanceFields, null, [typeof(string), typeof(SafeFileHandle)], null)!;
        var fakeMonitor = (SerialMonitor)constructor.Invoke([device.PortName, new SafeFileHandle(IntPtr.Zero, false)]);
        Field("monitor").SetValue(window, fakeMonitor);
        Invoke(window, "BeginAcceptance", [false]);
        var session = (HardwareAcceptance)Field("acceptance").GetValue(window)!;
        Check(!session.RequiresBootMarker && session.Interruption.Length == 0 && !session.AutomaticFinished &&
            (int)Field("acceptanceGeneration").GetValue(window)! > 0,
            "重新采集日志不操作无效复位句柄，创建独立检测窗口");
        Invoke(window, "SaveAcceptanceReport", null);
        string path = (string)Field("acceptanceReportPath").GetValue(window)!;
        using (var report = System.Text.Json.JsonDocument.Parse(File.ReadAllText(path, Utf8)))
            Check(report.RootElement.GetProperty("采集模式").GetString() == "仅日志检测" &&
                report.RootElement.GetProperty("固件").GetString()!.Contains("版本未核实"),
                "日志检测报告记录采集模式，不把烧录包版本当作设备版本");
        Invoke(window, "BeginAcceptance", [false]);
        var renewed = (HardwareAcceptance)Field("acceptance").GetValue(window)!;
        Check(!ReferenceEquals(session, renewed) && session.Interruption.Contains("重新开始") && !renewed.RequiresBootMarker,
            "重新采集保存上一轮结果并创建不复位的新会话");
        Invoke(window, "EndMonitor", ["检测结束"]);
        Check(renewed.Result == "未完成" && File.Exists((string)Field("acceptanceReportPath").GetValue(window)!),
            "日志模式结束时保存未完成报告");
    }

    private static FieldInfo Field(string name) => typeof(MainWindow).GetField(name, InstanceFields)!;
    private static void Invoke(MainWindow window, string name, object?[]? args) =>
        typeof(MainWindow).GetMethod(name, InstanceFields)!.Invoke(window, args);

    private static void Check(bool condition, string name)
    {
        if (!condition) throw new InvalidOperationException(name);
        passed++;
        Console.WriteLine("通过：" + name);
    }

    private sealed class ImmediateProgress<T>(Action<T> callback) : IProgress<T>
    {
        public void Report(T value) => callback(value);
    }
}
