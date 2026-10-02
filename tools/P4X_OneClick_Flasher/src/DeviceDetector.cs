// -*- coding: utf-8 -*-
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32;
using Microsoft.Win32.SafeHandles;

namespace P4XOneClickFlasher;

/// <summary>
/// 枚举在线的 ESP32-P4 USB-Serial-JTAG 串口。
/// 串口接口是 USB\VID_303A&amp;PID_1001&amp;MI_00，其父复合设备的实例 ID 末段是芯片 MAC，
/// 例如 USB\VID_303A&amp;PID_1001\80:F1:B2:D7:B7:DB。用 MAC 区分板子，芯片复位导致
/// COM 号重新枚举时也能认出是同一台。其他乐鑫芯片的 JTAG 口同为 PID_1001，
/// 误插时由 esptool 的 --chip 校验拒绝写入。
/// </summary>
internal static class DeviceDetector
{
    private const string PortInterfaceId = @"USB\VID_303A&PID_1001&MI_00";
    private const uint DigcfPresent = 0x00000002;
    private const uint DigcfAllClasses = 0x00000004;
    private const uint DicsFlagGlobal = 0x00000001;
    private const uint DiregDev = 0x00000001;
    private const uint KeyRead = 0x00020019;
    private static readonly IntPtr InvalidHandleValue = new(-1);

    public static IReadOnlyList<EspDevice> Detect()
    {
        IntPtr deviceInfoSet = SetupDiGetClassDevs(IntPtr.Zero, "USB", IntPtr.Zero, DigcfPresent | DigcfAllClasses);
        if (deviceInfoSet == InvalidHandleValue)
        {
            throw new Win32Exception(Marshal.GetLastWin32Error(), "无法枚举 Windows USB 设备");
        }

        List<EspDevice> devices = new();
        try
        {
            SP_DEVINFO_DATA data = new() { cbSize = (uint)Marshal.SizeOf<SP_DEVINFO_DATA>() };
            for (uint index = 0; SetupDiEnumDeviceInfo(deviceInfoSet, index, ref data); index++)
            {
                string instanceId = GetInstanceId(deviceInfoSet, ref data);
                if (!instanceId.StartsWith(PortInterfaceId, StringComparison.OrdinalIgnoreCase)) continue;

                string portName = GetPortName(deviceInfoSet, ref data);
                if (string.IsNullOrWhiteSpace(portName)) continue;

                string parentId = GetParentInstanceId(data.DevInst);
                int separator = parentId.LastIndexOf('\\');
                string mac = separator >= 0 ? parentId[(separator + 1)..] : instanceId;
                devices.Add(new EspDevice(mac.ToUpperInvariant(), portName));
            }
        }
        finally
        {
            SetupDiDestroyDeviceInfoList(deviceInfoSet);
        }

        return devices.OrderBy(d => d.PortName, StringComparer.OrdinalIgnoreCase).ToList();
    }

    private static string GetPortName(IntPtr deviceInfoSet, ref SP_DEVINFO_DATA data)
    {
        IntPtr key = SetupDiOpenDevRegKey(deviceInfoSet, ref data, DicsFlagGlobal, 0, DiregDev, KeyRead);
        if (key == InvalidHandleValue || key == IntPtr.Zero) return string.Empty;
        using RegistryKey registryKey = RegistryKey.FromHandle(new SafeRegistryHandle(key, true));
        return registryKey.GetValue("PortName") as string ?? string.Empty;
    }

    private static string GetInstanceId(IntPtr deviceInfoSet, ref SP_DEVINFO_DATA data)
    {
        StringBuilder builder = new(1024);
        return SetupDiGetDeviceInstanceId(deviceInfoSet, ref data, builder, builder.Capacity, out _)
            ? builder.ToString()
            : string.Empty;
    }

    private static string GetParentInstanceId(uint devInst)
    {
        if (CM_Get_Parent(out uint parent, devInst, 0) != 0) return string.Empty;
        StringBuilder builder = new(1024);
        return CM_Get_Device_ID(parent, builder, builder.Capacity, 0) == 0 ? builder.ToString() : string.Empty;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct SP_DEVINFO_DATA
    {
        public uint cbSize;
        public Guid ClassGuid;
        public uint DevInst;
        public IntPtr Reserved;
    }

    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr SetupDiGetClassDevs(IntPtr classGuid, string? enumerator, IntPtr parentWindow, uint flags);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern bool SetupDiEnumDeviceInfo(IntPtr deviceInfoSet, uint memberIndex, ref SP_DEVINFO_DATA deviceInfoData);

    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool SetupDiGetDeviceInstanceId(
        IntPtr deviceInfoSet,
        ref SP_DEVINFO_DATA deviceInfoData,
        StringBuilder deviceInstanceId,
        int deviceInstanceIdSize,
        out int requiredSize);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern IntPtr SetupDiOpenDevRegKey(
        IntPtr deviceInfoSet,
        ref SP_DEVINFO_DATA deviceInfoData,
        uint scope,
        uint hwProfile,
        uint keyType,
        uint samDesired);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern bool SetupDiDestroyDeviceInfoList(IntPtr deviceInfoSet);

    [DllImport("cfgmgr32.dll")]
    private static extern int CM_Get_Parent(out uint parentDevInst, uint devInst, uint flags);

    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)]
    private static extern int CM_Get_Device_ID(uint devInst, StringBuilder buffer, int bufferLen, uint flags);
}
