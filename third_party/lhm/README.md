LibreHardwareMonitorLib 0.9.4 (net472) 与 HidSharp 2.1.0，用于 WallMotion 的 CPU 温度辅助程序 `tools/WmCpuTemp.cs`。

- LibreHardwareMonitor: https://github.com/LibreHardwareMonitor/LibreHardwareMonitor （MPL-2.0）
- HidSharp: https://github.com/InteropServices/HidSharp （Apache-2.0）

随程序分发 `WmCpuTemp.exe`、`LibreHardwareMonitorLib.dll`、`HidSharp.dll`，用于在 ACPI/WMI 不提供 CPU 温度的平台（如 AMD Ryzen）读取 CPU 封装温度。

构建时从 `LibreHardwareMonitorLib.dll` 中提取其内嵌的 WinRing0x64 驱动为 `build\WmCpuTemp.sys`（WinRing0 1.2.0.5，OpenLibSys.org / Noriyuki MIYAZAKI，BSD 3-Clause 许可）。`WmCpuTemp.exe` 首次运行会以管理员权限注册一次 `R0WmCpuTemp` 内核驱动服务（开机自启），之后主程序以普通权限即可读取 CPU 温度。注意：WinRing0 属于已知存在本地权限提升漏洞的驱动，仅用于本地硬件传感器读取；如系统启用了“Microsoft 易受攻击驱动程序阻止列表”，该驱动可能被系统拦截。
