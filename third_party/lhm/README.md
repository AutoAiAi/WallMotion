LibreHardwareMonitorLib 0.9.6 (net472) 及运行时依赖，用于 WallMotion 的 CPU 温度辅助程序 `tools/WmCpuTemp.cs`。

- LibreHardwareMonitor: https://github.com/LibreHardwareMonitor/LibreHardwareMonitor （MPL-2.0）
- HidSharp: https://github.com/InteropServices/HidSharp （Apache-2.0）
- RAMSPDToolkit-NDD: https://github.com/Blacktempel/RAMSPDToolkit-NDD （MIT）
- DiskInfoToolkit: https://github.com/Blacktempel/DiskInfoToolkit （MIT）
- BlackSharp.Core: https://github.com/Blacktempel/BlackSharp （MIT）
- PawnIO: https://github.com/namazso/PawnIO （官方签名驱动，安装器 PawnIO_setup.exe 原样随程序分发，可自由再分发）
- 运行时依赖：System.Memory、System.Buffers、System.Numerics.Vectors、System.Runtime.CompilerServices.Unsafe、System.Threading.Tasks.Extensions（MIT）

随程序分发 `WmCpuTemp.exe`、`LibreHardwareMonitorLib.dll`、`HidSharp.dll`、`RAMSPDToolkit-NDD.dll`、`DiskInfoToolkit.dll`、`BlackSharp.Core.dll`、System.* 依赖 DLL 以及官方签名的 `PawnIO_setup.exe`，用于在 ACPI/WMI 不提供 CPU 温度的平台（如 AMD Ryzen）读取 CPU 封装温度。

从 LibreHardwareMonitor 0.9.5 起，读取 CPU 温度改用 PawnIO 驱动，不再使用旧版 WinRing0。`WmCpuTemp.exe --install` 会清理旧版本注册的 `R0WmCpuTemp` 漏洞驱动服务及其 `%ProgramData%\3A Wall Motion\WmCpuTemp.sys`，以管理员权限运行一次 `PawnIO_setup.exe -install -silent` 静默安装 PawnIO，并注册 LocalSystem 常驻服务 `WmCpuTempSvc`，每秒把最新 CPU 温度写入 `%ProgramData%\3A Wall Motion\cpu_temp.dat` 供主程序普通权限读取。PawnIO 是兼容 HVCI 的已签名内核驱动，只运行经维护者签名的传感器模块，不会被 Windows“易受攻击驱动程序阻止列表”拦截。
