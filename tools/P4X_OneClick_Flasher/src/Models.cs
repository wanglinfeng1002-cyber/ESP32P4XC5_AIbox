// -*- coding: utf-8 -*-
namespace P4XOneClickFlasher;

/// <summary>一台在线的 ESP32-P4 USB-Serial-JTAG 设备，Mac 取自 USB 序列号，用于区分不同板子。</summary>
internal sealed record EspDevice(string Mac, string PortName);

internal sealed record FlashSegment(uint Offset, string FileName, long Size);

internal sealed class FlashLayout
{
    public string Chip { get; init; } = "esp32p4";
    public string FlashMode { get; init; } = "dio";
    public string FlashFreq { get; init; } = "80m";
    public string FlashSize { get; init; } = "16MB";
    public int Baud { get; init; } = 460800;
    /// <summary>放在子命令前的全局参数，如 --no-stub。</summary>
    public string GlobalArgs { get; init; } = string.Empty;
    /// <summary>write-flash 子命令参数，如 --compress。</summary>
    public string WriteArgs { get; init; } = string.Empty;
    public IReadOnlyList<FlashSegment> Segments { get; init; } = Array.Empty<FlashSegment>();
    public long TotalBytes => Segments.Sum(s => s.Size);
}

internal sealed class BurnResult
{
    public bool Success { get; init; }
    public string Message { get; init; } = string.Empty;
    public string LogPath { get; init; } = string.Empty;
    public string LogError { get; init; } = string.Empty;
    public TimeSpan Duration { get; init; }
}
