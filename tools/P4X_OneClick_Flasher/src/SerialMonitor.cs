// -*- coding: utf-8 -*-
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace P4XOneClickFlasher;

/// <summary>
/// 串口日志读取。.NET 8 不自带 System.IO.Ports，这里直接调用 Win32 串口 API，
/// 避免为一个只读串口引入额外 NuGet 依赖。
/// </summary>
internal sealed class SerialMonitor : IDisposable
{
    private const uint GenericRead = 0x80000000;
    private const uint GenericWrite = 0x40000000;
    private const uint OpenExisting = 3;
    private const uint SetRts = 3;
    private const uint ClrRts = 4;
    private const uint ClrDtr = 6;
    private const uint MaxDword = 0xFFFFFFFF;

    private readonly SafeFileHandle handle;
    private readonly Thread readThread;
    private readonly Decoder decoder = new UTF8Encoding(false).GetDecoder();
    private readonly StringBuilder pending = new();
    private volatile bool disposed;

    public string PortName { get; }

    /// <summary>收到完整一行（已去掉换行）。在后台线程触发。</summary>
    public event Action<string>? LineReceived;

    /// <summary>串口被拔出或读失败。在后台线程触发，只触发一次。</summary>
    public event Action? Disconnected;

    private SerialMonitor(string portName, SafeFileHandle handle)
    {
        PortName = portName;
        this.handle = handle;
        readThread = new Thread(ReadLoop) { IsBackground = true, Name = "串口日志 " + portName };
    }

    public static SerialMonitor Open(string portName, int baudRate)
    {
        SafeFileHandle handle = CreateFile(@"\\.\" + portName, GenericRead | GenericWrite, 0, IntPtr.Zero, OpenExisting, 0, IntPtr.Zero);
        if (handle.IsInvalid)
        {
            throw new Win32Exception(Marshal.GetLastWin32Error(), $"无法打开 {portName}");
        }

        try
        {
            DCB dcb = new() { DCBlength = (uint)Marshal.SizeOf<DCB>() };
            if (!GetCommState(handle, ref dcb)) throw new Win32Exception(Marshal.GetLastWin32Error(), "读取串口参数失败");
            dcb.BaudRate = (uint)baudRate;
            dcb.ByteSize = 8;
            dcb.Parity = 0;
            dcb.StopBits = 0;
            // fBinary=1，其余流控位清零；DTR/RTS 均为 DISABLE，避免 USB-Serial-JTAG 把芯片拉进下载模式
            dcb.Flags = 0x0001;
            if (!SetCommState(handle, ref dcb)) throw new Win32Exception(Marshal.GetLastWin32Error(), "设置串口参数失败");

            // 有数据立即返回，无数据最多等 200ms，便于后台线程及时响应关闭
            COMMTIMEOUTS timeouts = new()
            {
                ReadIntervalTimeout = MaxDword,
                ReadTotalTimeoutMultiplier = MaxDword,
                ReadTotalTimeoutConstant = 200,
            };
            if (!SetCommTimeouts(handle, ref timeouts)) throw new Win32Exception(Marshal.GetLastWin32Error(), "设置串口超时失败");
        }
        catch
        {
            handle.Dispose();
            throw;
        }

        SerialMonitor monitor = new(portName, handle);
        return monitor;
    }

    public void Start() => readThread.Start();

    /// <summary>按 esptool hard-reset 的时序拉一次 RTS 复位芯片。</summary>
    public void ResetChip()
    {
        if (disposed) throw new ObjectDisposedException(nameof(SerialMonitor), "日志串口已关闭");
        if (!PurgeComm(handle, 8)) throw new Win32Exception(Marshal.GetLastWin32Error(), "清除复位前的串口缓存失败");
        SetControlLine(ClrDtr);
        SetControlLine(SetRts);
        Thread.Sleep(100);
        SetControlLine(ClrRts);
    }

    private void SetControlLine(uint operation)
    {
        if (!EscapeCommFunction(handle, operation)) throw new Win32Exception(Marshal.GetLastWin32Error(), "设置串口复位控制线失败");
    }

    private void ReadLoop()
    {
        try
        {
            ReadAvailableLines();
        }
        finally
        {
            if (pending.Length > 0) EmitPending();
        }
    }

    private void ReadAvailableLines()
    {
        byte[] buffer = new byte[4096];
        char[] chars = new char[buffer.Length * 2 + 8];
        DateTime lastData = DateTime.Now;

        while (!disposed)
        {
            if (!ReadFile(handle, buffer, (uint)buffer.Length, out uint read, IntPtr.Zero))
            {
                if (!disposed) Disconnected?.Invoke();
                return;
            }

            if (read > 0)
            {
                int count = decoder.GetChars(buffer, 0, (int)read, chars, 0);
                for (int i = 0; i < count; i++)
                {
                    if (chars[i] == '\n')
                    {
                        EmitPending();
                    }
                    else if (chars[i] != '\r')
                    {
                        pending.Append(chars[i]);
                    }
                }
                lastData = DateTime.Now;
            }
            else if (pending.Length > 0 && (DateTime.Now - lastData).TotalMilliseconds > 300)
            {
                // 没有换行的残余内容（如提示符）空闲一会后也输出
                EmitPending();
            }
        }
    }

    private void EmitPending()
    {
        string line = pending.ToString();
        pending.Clear();
        LineReceived?.Invoke(line);
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        // ReadFile 的 200ms 超时保证线程能退出，等待尾行入队后才关闭句柄。
        if (readThread.IsAlive && Thread.CurrentThread != readThread) readThread.Join();
        handle.Dispose();
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct DCB
    {
        public uint DCBlength;
        public uint BaudRate;
        public uint Flags;
        public ushort wReserved;
        public ushort XonLim;
        public ushort XoffLim;
        public byte ByteSize;
        public byte Parity;
        public byte StopBits;
        public sbyte XonChar;
        public sbyte XoffChar;
        public sbyte ErrorChar;
        public sbyte EofChar;
        public sbyte EvtChar;
        public ushort wReserved1;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct COMMTIMEOUTS
    {
        public uint ReadIntervalTimeout;
        public uint ReadTotalTimeoutMultiplier;
        public uint ReadTotalTimeoutConstant;
        public uint WriteTotalTimeoutMultiplier;
        public uint WriteTotalTimeoutConstant;
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateFile(
        string fileName,
        uint desiredAccess,
        uint shareMode,
        IntPtr securityAttributes,
        uint creationDisposition,
        uint flagsAndAttributes,
        IntPtr templateFile);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool GetCommState(SafeFileHandle file, ref DCB dcb);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool SetCommState(SafeFileHandle file, ref DCB dcb);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool SetCommTimeouts(SafeFileHandle file, ref COMMTIMEOUTS timeouts);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool EscapeCommFunction(SafeFileHandle file, uint function);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool PurgeComm(SafeFileHandle file, uint flags);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool ReadFile(SafeFileHandle file, byte[] buffer, uint toRead, out uint read, IntPtr overlapped);
}
