// -*- coding: utf-8 -*-
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

namespace P4XOneClickFlasher;

internal sealed partial class BurnService
{
    private const string EsptoolFileName = "esptool.exe";
    private const string LayoutFileName = "flash_layout.ini";
    private const string ManifestFileName = "payload.sha256";

    private readonly string payloadDirectory;

    public FlashLayout Layout { get; }
    public string LogDirectory { get; }

    public BurnService(string baseDirectory, string logDirectory)
    {
        payloadDirectory = Path.Combine(baseDirectory, "payload");
        LogDirectory = logDirectory;
        Layout = LoadLayout();
    }

    /// <summary>启动时完整校验一次固件包，避免拷贝不全或被替换的包进入量产。</summary>
    public void VerifyPayload()
    {
        string manifestPath = Path.Combine(payloadDirectory, ManifestFileName);
        if (!File.Exists(manifestPath)) throw new FileNotFoundException("缺少固件校验清单 payload.sha256", manifestPath);

        Dictionary<string, string> expected = new(StringComparer.OrdinalIgnoreCase);
        foreach (string rawLine in File.ReadAllLines(manifestPath, Encoding.UTF8))
        {
            string line = rawLine.Trim();
            if (line.Length == 0 || line.StartsWith('#')) continue;
            string[] parts = line.Split([' ', '\t'], 2, StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length < 2) throw new InvalidDataException("固件校验清单格式错误");
            expected[parts[1].TrimStart('*').Trim()] = parts[0];
        }

        IEnumerable<string> required = Layout.Segments.Select(s => s.FileName).Append(EsptoolFileName).Append(LayoutFileName);
        foreach (string fileName in required)
        {
            string path = Path.Combine(payloadDirectory, fileName);
            if (!File.Exists(path)) throw new FileNotFoundException("缺少烧录文件：" + fileName, path);
            if (!expected.TryGetValue(fileName, out string? expectedHash)) throw new InvalidDataException("校验清单缺少：" + fileName);
            if (!CalculateSha256(path).Equals(expectedHash, StringComparison.OrdinalIgnoreCase))
            {
                throw new InvalidDataException("烧录文件校验失败：" + fileName);
            }
        }
    }

    public async Task<BurnResult> RunAsync(EspDevice device, IProgress<string> log, IProgress<double> percent)
    {
        Stopwatch stopwatch = Stopwatch.StartNew();
        Directory.CreateDirectory(LogDirectory);
        string logPath = Path.Combine(LogDirectory, $"烧录日志_{DateTime.Now:yyyyMMdd_HHmmss}_{FileSafeMac(device.Mac)}.txt");
        StringBuilder output = new();

        try
        {
            ProcessStartInfo startInfo = new()
            {
                FileName = Path.Combine(payloadDirectory, EsptoolFileName),
                WorkingDirectory = payloadDirectory,
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
            };
            // esptool 是 PyInstaller 打包的 Python 程序，强制 UTF-8 输出，避免中文系统下按 GBK 输出乱码
            startInfo.Environment["PYTHONUTF8"] = "1";
            startInfo.Environment["PYTHONIOENCODING"] = "utf-8";
            foreach (string argument in BuildArguments(device.PortName)) startInfo.ArgumentList.Add(argument);

            log.Report($"执行：esptool {string.Join(' ', startInfo.ArgumentList)}");
            using Process process = new() { StartInfo = startInfo };
            process.Start();

            void HandleLine(string line)
            {
                lock (output) output.AppendLine(line);
                Match match = WritingAtRegex().Match(line);
                if (match.Success)
                {
                    uint address = uint.Parse(match.Groups[1].Value, NumberStyles.HexNumber, CultureInfo.InvariantCulture);
                    percent.Report(CalculateProgress(address));
                    return;
                }
                log.Report(line);
            }

            Task stdoutTask = PumpAsync(process.StandardOutput.BaseStream, HandleLine);
            Task stderrTask = PumpAsync(process.StandardError.BaseStream, HandleLine);
            await process.WaitForExitAsync();
            await Task.WhenAll(stdoutTask, stderrTask);

            string text;
            lock (output) text = output.ToString();
            await File.WriteAllTextAsync(logPath, text, new UTF8Encoding(false));

            int verified = Regex.Matches(text, "Hash of data verified", RegexOptions.IgnoreCase).Count;
            bool success = process.ExitCode == 0 && verified >= Layout.Segments.Count;
            return new BurnResult
            {
                Success = success,
                Message = success ? "烧录成功" : DescribeFailure(text, process.ExitCode, verified),
                LogPath = logPath,
                Duration = stopwatch.Elapsed,
            };
        }
        catch (Exception exception)
        {
            try
            {
                await File.WriteAllTextAsync(logPath, output + Environment.NewLine + exception, new UTF8Encoding(false));
            }
            catch
            {
                // 日志写入失败不能覆盖真正的烧录异常。
            }
            return new BurnResult { Success = false, Message = "执行异常：" + exception.Message, LogPath = logPath, Duration = stopwatch.Elapsed };
        }
    }

    private IEnumerable<string> BuildArguments(string portName)
    {
        List<string> args = ["--chip", Layout.Chip, "-p", portName, "-b", Layout.Baud.ToString(CultureInfo.InvariantCulture),
            "--before", "default-reset", "--after", "hard-reset"];
        args.AddRange(SplitArgs(Layout.GlobalArgs));
        args.AddRange(["write-flash", "--flash-mode", Layout.FlashMode, "--flash-freq", Layout.FlashFreq, "--flash-size", Layout.FlashSize]);
        args.AddRange(SplitArgs(Layout.WriteArgs));
        foreach (FlashSegment segment in Layout.Segments)
        {
            args.Add("0x" + segment.Offset.ToString("X", CultureInfo.InvariantCulture));
            args.Add(segment.FileName);
        }
        return args;
    }

    private double CalculateProgress(uint address)
    {
        long done = 0;
        foreach (FlashSegment segment in Layout.Segments)
        {
            if (address >= segment.Offset && address < segment.Offset + segment.Size)
            {
                done += address - segment.Offset;
                break;
            }
            if (address >= segment.Offset + segment.Size) done += segment.Size;
        }
        return Layout.TotalBytes == 0 ? 0 : Math.Min(100.0, done * 100.0 / Layout.TotalBytes);
    }

    private static string DescribeFailure(string text, int exitCode, int verified)
    {
        if (Regex.IsMatch(text, @"This chip is .* not ESP32-P4|Wrong --chip argument", RegexOptions.IgnoreCase))
            return "芯片型号不是 ESP32-P4，已拒绝写入";
        if (text.Contains("could not open port", StringComparison.OrdinalIgnoreCase) ||
            text.Contains("port is busy", StringComparison.OrdinalIgnoreCase))
            return "串口无法打开，可能被其他串口工具占用";
        if (text.Contains("Failed to connect", StringComparison.OrdinalIgnoreCase) ||
            text.Contains("No serial data received", StringComparison.OrdinalIgnoreCase))
            return "无法与芯片握手，按住 BOOT 键重新上电后再试";
        if (text.Contains("Serial data stream stopped", StringComparison.OrdinalIgnoreCase))
            return "下载中 USB 数据流中断（芯片中途复位），请确认 esptool 支持本芯片版本后重插再试";
        if (text.Contains("timeout", StringComparison.OrdinalIgnoreCase))
            return "USB 通讯超时，检查线材或换 USB 口";
        if (text.Contains("MD5 of file does not match", StringComparison.OrdinalIgnoreCase))
            return "写入后校验不一致，Flash 可能异常";
        return exitCode == 0
            ? $"未收到全部分段的校验成功标志（{verified} 段）"
            : $"esptool 退出码 {exitCode}";
    }

    private static async Task PumpAsync(Stream stream, Action<string> onLine)
    {
        // esptool 用 \r 刷新进度，按 \r 和 \n 都切行
        Decoder decoder = new UTF8Encoding(false).GetDecoder();
        byte[] buffer = new byte[4096];
        char[] chars = new char[buffer.Length * 2 + 8];
        StringBuilder line = new();
        int read;
        while ((read = await stream.ReadAsync(buffer)) > 0)
        {
            int count = decoder.GetChars(buffer, 0, read, chars, 0);
            for (int i = 0; i < count; i++)
            {
                if (chars[i] == '\r' || chars[i] == '\n')
                {
                    if (line.Length > 0) onLine(line.ToString().TrimEnd());
                    line.Clear();
                }
                else
                {
                    line.Append(chars[i]);
                }
            }
        }
        if (line.Length > 0) onLine(line.ToString().TrimEnd());
    }

    private FlashLayout LoadLayout()
    {
        string path = Path.Combine(payloadDirectory, LayoutFileName);
        if (!File.Exists(path)) throw new FileNotFoundException("缺少烧录布局 flash_layout.ini", path);

        Dictionary<string, string> values = new(StringComparer.OrdinalIgnoreCase);
        List<FlashSegment> segments = new();
        foreach (string rawLine in File.ReadAllLines(path, Encoding.UTF8))
        {
            string line = rawLine.Trim();
            if (line.Length == 0 || line.StartsWith('#') || line.StartsWith(';')) continue;
            int separator = line.IndexOf('=');
            if (separator <= 0) continue;
            string key = line[..separator].Trim();
            string value = line[(separator + 1)..].Trim();
            if (key.Equals("Segment", StringComparison.OrdinalIgnoreCase))
            {
                string[] parts = value.Split(',', 2, StringSplitOptions.TrimEntries);
                if (parts.Length != 2) throw new InvalidDataException("烧录布局分段格式错误：" + value);
                uint offset = Convert.ToUInt32(parts[0], 16);
                string file = Path.Combine(payloadDirectory, parts[1]);
                long size = File.Exists(file) ? new FileInfo(file).Length : 0;
                segments.Add(new FlashSegment(offset, parts[1], size));
            }
            else
            {
                values[key] = value;
            }
        }
        if (segments.Count == 0) throw new InvalidDataException("烧录布局没有任何分段");

        return new FlashLayout
        {
            Chip = values.GetValueOrDefault("Chip", "esp32p4"),
            FlashMode = values.GetValueOrDefault("FlashMode", "dio"),
            FlashFreq = values.GetValueOrDefault("FlashFreq", "80m"),
            FlashSize = values.GetValueOrDefault("FlashSize", "16MB"),
            Baud = int.Parse(values.GetValueOrDefault("Baud", "460800"), CultureInfo.InvariantCulture),
            GlobalArgs = values.GetValueOrDefault("GlobalArgs", string.Empty),
            WriteArgs = values.GetValueOrDefault("WriteArgs", string.Empty),
            Segments = segments.OrderBy(s => s.Offset).ToList(),
        };
    }

    private static IEnumerable<string> SplitArgs(string text) =>
        text.Split(' ', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);

    public static string FileSafeMac(string mac) => mac.Replace(":", string.Empty);

    private static string CalculateSha256(string path)
    {
        using FileStream stream = File.OpenRead(path);
        return Convert.ToHexString(SHA256.HashData(stream));
    }

    [GeneratedRegex(@"Writing at 0x([0-9a-fA-F]+)")]
    private static partial Regex WritingAtRegex();
}
