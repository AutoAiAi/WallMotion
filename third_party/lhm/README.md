LibreHardwareMonitorLib 0.9.4 (net472) 与 HidSharp 2.1.0，用于 WallMotion 的 CPU 温度辅助程序 `tools/WmCpuTemp.cs`。

- LibreHardwareMonitor: https://github.com/LibreHardwareMonitor/LibreHardwareMonitor （MPL-2.0）
- HidSharp: https://github.com/InteropServices/HidSharp （Apache-2.0）

随程序分发 `WmCpuTemp.exe`、`LibreHardwareMonitorLib.dll`、`HidSharp.dll`，用于在 ACPI/WMI 不提供 CPU 温度的平台（如 AMD Ryzen）读取 CPU 封装温度。
