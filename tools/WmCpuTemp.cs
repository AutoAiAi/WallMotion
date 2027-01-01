using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Security.Principal;
using System.ServiceProcess;
using System.Threading;
using LibreHardwareMonitor.Hardware;

// WallMotion CPU 温度辅助程序（LibreHardwareMonitor 0.9.6 + PawnIO 签名驱动）
//
// 旧版使用 WinRing0（WmCpuTemp.sys），会被 Windows“易受攻击驱动程序阻止列表”拦截。
// 新版改用 LibreHardwareMonitor 0.9.6 支持的 PawnIO 签名驱动，并以 LocalSystem 服务
// （WmCpuTempSvc）常驻读取 CPU 温度，把最新温度写入 %ProgramData%\3A Wall Motion\cpu_temp.dat，
// 主程序以普通权限直接读取该文件，无需每次提权。
//
// 命令行：
//   --install [--out file]：管理员执行一次：清理旧 R0WmCpuTemp 漏洞驱动服务，安装 PawnIO，
//                          并安装/更新/启动 WmCpuTempSvc 服务。
//   --service             ：由 Windows 服务管理器调用，常驻读取温度并写入 cpu_temp.dat。
//   无参数                ：读取一次并打印温度（调试用）。
class WmCpuTemp
{
    const string ServiceName = "WmCpuTempSvc";
    const string LegacyServiceName = "R0WmCpuTemp";
    const string TempFileName = "cpu_temp.dat";

    static bool IsAdmin()
    {
        try
        {
            using (WindowsIdentity id = WindowsIdentity.GetCurrent())
                return new WindowsPrincipal(id).IsInRole(WindowsBuiltInRole.Administrator);
        }
        catch { return false; }
    }

    static string SelfPath()
    {
        return Assembly.GetExecutingAssembly().Location;
    }

    static string ExeDir()
    {
        return Path.GetDirectoryName(SelfPath()) ?? "";
    }

    static string DataDir()
    {
        return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "3A Wall Motion");
    }

    static string TempFilePath()
    {
        return Path.Combine(DataDir(), TempFileName);
    }

    static int RunHidden(string exe, string args, out string output, int timeoutMs = 6000)
    {
        output = "";
        try
        {
            ProcessStartInfo psi = new ProcessStartInfo(exe, args);
            psi.UseShellExecute = false;
            psi.CreateNoWindow = true;
            psi.WindowStyle = ProcessWindowStyle.Hidden;
            psi.RedirectStandardOutput = true;
            psi.RedirectStandardError = true;
            using (Process p = Process.Start(psi))
            {
                if (p == null) return -1;
                output = p.StandardOutput.ReadToEnd() + p.StandardError.ReadToEnd();
                if (!p.WaitForExit(timeoutMs))
                {
                    try { p.Kill(); } catch { }
                    return -2;
                }
                return p.ExitCode;
            }
        }
        catch { return -1; }
    }

    static bool PawnIoInstalled()
    {
        try { return LibreHardwareMonitor.PawnIo.PawnIo.IsInstalled; }
        catch { return false; }
    }

    // 清理早期版本安装的 WinRing0 驱动服务与残留文件（Windows 会提示“漏洞驱动拦截”）。
    static void CleanupLegacyDriver()
    {
        try
        {
            string sc = Path.Combine(Environment.SystemDirectory, "sc.exe");
            string outText;
            RunHidden(sc, "stop " + LegacyServiceName, out outText, 4000);
            RunHidden(sc, "delete " + LegacyServiceName, out outText, 4000);
            string oldDrv = Path.Combine(DataDir(), "WmCpuTemp.sys");
            for (int k = 0; k < 6 && File.Exists(oldDrv); ++k)
            {
                try { File.Delete(oldDrv); } catch { Thread.Sleep(150); }
            }
        }
        catch { }
    }

    // 以当前管理员身份静默运行随程序分发的 PawnIO 安装器（已安装时跳过，避免重复安装报错）。
    static bool RunPawnIoSetup()
    {
        if (PawnIoInstalled()) return true;
        string setup = Path.Combine(ExeDir(), "PawnIO_setup.exe");
        if (!File.Exists(setup)) return false;
        try
        {
            ProcessStartInfo psi = new ProcessStartInfo(setup, "-install -silent");
            psi.UseShellExecute = false;
            psi.CreateNoWindow = true;
            psi.WindowStyle = ProcessWindowStyle.Hidden;
            psi.RedirectStandardOutput = true;
            psi.RedirectStandardError = true;
            using (Process p = Process.Start(psi))
            {
                if (p == null) return false;
                p.StandardOutput.ReadToEnd();
                p.StandardError.ReadToEnd();
                if (!p.WaitForExit(90000))
                {
                    try { p.Kill(); } catch { }
                    return false;
                }
            }
        }
        catch { return false; }
        return PawnIoInstalled();
    }

    static double PickTemp(Computer c)
    {
        double val = -1;
        double fallback = -1;
        foreach (IHardware h in c.Hardware)
        {
            if (h.HardwareType != HardwareType.Cpu) continue;
            h.Update();
            foreach (ISensor s in h.Sensors)
            {
                if (s.SensorType != SensorType.Temperature || !s.Value.HasValue) continue;
                double v = s.Value.Value;
                if (v <= 0 || v >= 150) continue;
                if (fallback < 0) fallback = v;
                string n = (s.Name ?? "").ToLowerInvariant();
                if (n.Contains("tctl") || n.Contains("tdie") || n.Contains("package"))
                {
                    val = v;
                    break;
                }
            }
            if (val > 0) break;
            foreach (IHardware sub in h.SubHardware)
            {
                sub.Update();
                foreach (ISensor s in sub.Sensors)
                {
                    if (s.SensorType != SensorType.Temperature || !s.Value.HasValue) continue;
                    double v = s.Value.Value;
                    if (v > 0 && v < 150 && fallback < 0) fallback = v;
                }
            }
        }
        if (val <= 0) val = fallback;
        return val;
    }

    static double ReadTemp(Computer c)
    {
        if (c == null) return -1;
        double val = -1;
        for (int k = 0; k < 4 && val <= 0; ++k)
        {
            if (k > 0) Thread.Sleep(150);
            try { val = PickTemp(c); } catch { }
        }
        return val;
    }

    static Computer OpenComputer()
    {
        try
        {
            Computer c = new Computer();
            c.IsCpuEnabled = true;
            c.Open();
            return c;
        }
        catch { return null; }
    }

    static double ReadOnce(out Computer c)
    {
        c = OpenComputer();
        return ReadTemp(c);
    }

    static bool WriteTempFile(double val)
    {
        try
        {
            string dir = DataDir();
            Directory.CreateDirectory(dir);
            string dst = Path.Combine(dir, TempFileName);
            string tmp = Path.Combine(dir, TempFileName + ".tmp");
            string text = val.ToString("0.0", CultureInfo.InvariantCulture);
            File.WriteAllText(tmp, text);
            if (File.Exists(dst))
            {
                try { File.Replace(tmp, dst, null); }
                catch
                {
                    try { File.Delete(dst); } catch { }
                    File.Move(tmp, dst);
                }
            }
            else
            {
                File.Move(tmp, dst);
            }
            return true;
        }
        catch { return false; }
    }

    // 安装/更新 WmCpuTempSvc 服务（LocalSystem 常驻，有权限访问 PawnIO 设备）。
    static bool EnsureService()
    {
        string sc = Path.Combine(Environment.SystemDirectory, "sc.exe");
        string self = SelfPath();
        string outText;
        // sc.exe 参数中的 binPath 需要保留 exe 路径引号
        string binEsc = "\\\"" + self.Replace("\"", "\\\"") + "\\\" --service";
        string args = "create " + ServiceName + " binPath= \"" + binEsc + "\" start= auto DisplayName= \"3A CPU Temp Service\"";
        int rc = RunHidden(sc, args, out outText, 8000);
        if (rc != 0)
        {
            args = "config " + ServiceName + " binPath= \"" + binEsc + "\" start= auto";
            RunHidden(sc, args, out outText, 8000);
        }
        RunHidden(sc, "stop " + ServiceName, out outText, 6000);
        Thread.Sleep(700);
        RunHidden(sc, "start " + ServiceName, out outText, 12000);
        for (int k = 0; k < 20; ++k)
        {
            rc = RunHidden(sc, "query " + ServiceName, out outText, 3000);
            if (outText.IndexOf("RUNNING", StringComparison.OrdinalIgnoreCase) >= 0) return true;
            Thread.Sleep(250);
        }
        return false;
    }

    static int RunInstall(string outFile)
    {
        if (!IsAdmin()) return 3;
        CleanupLegacyDriver();
        if (!RunPawnIoSetup()) return 2;
        if (!EnsureService()) return 4;
        // 等待服务写出第一拍温度
        for (int k = 0; k < 20; ++k)
        {
            try { if (File.Exists(TempFilePath())) break; } catch { }
            Thread.Sleep(200);
        }
        if (!string.IsNullOrEmpty(outFile))
        {
            try { File.WriteAllText(outFile, "OK"); } catch { return 5; }
        }
        return 0;
    }

    public class TempService : ServiceBase
    {
        readonly ManualResetEvent stopEvent = new ManualResetEvent(false);
        Thread worker;

        public TempService()
        {
            ServiceName = WmCpuTemp.ServiceName;
            CanStop = true;
            CanPauseAndContinue = false;
            AutoLog = false;
        }

        protected override void OnStart(string[] args)
        {
            stopEvent.Reset();
            worker = new Thread(Work);
            worker.IsBackground = true;
            worker.Start();
        }

        protected override void OnStop()
        {
            stopEvent.Set();
            try { if (worker != null) worker.Join(5000); } catch { }
        }

        void Work()
        {
            Computer c = OpenComputer();
            int fails = 0;
            for (;;)
            {
                double v = ReadTemp(c);
                if (v > 0)
                {
                    fails = 0;
                    WriteTempFile(v);
                }
                else
                {
                    ++fails;
                    if (fails >= 3)
                    {
                        if (c != null) { try { c.Close(); } catch { } c = null; }
                        c = OpenComputer();
                        fails = 0;
                    }
                }
                if (stopEvent.WaitOne(1000)) break;
            }
            if (c != null) { try { c.Close(); } catch { } }
        }
    }

    static void Emit(double val)
    {
        Console.WriteLine(val.ToString("0.0", CultureInfo.InvariantCulture));
        try { Console.Out.Flush(); } catch { }
    }

    static int Main(string[] args)
    {
        try
        {
            string outFile = null;
            bool serveService = false, install = false;
            for (int i = 0; i < args.Length; ++i)
            {
                if (args[i] == "--out" && i + 1 < args.Length) outFile = args[++i];
                else if (args[i] == "--service") serveService = true;
                else if (args[i] == "--install") install = true;
            }

            if (install) return RunInstall(outFile);
            if (serveService)
            {
                ServiceBase.Run(new TempService());
                return 0;
            }

            // 调试：单次读取
            if (!PawnIoInstalled())
            {
                if (IsAdmin())
                {
                    CleanupLegacyDriver();
                    RunPawnIoSetup();
                }
            }
            Computer c = null;
            double val = PawnIoInstalled() ? ReadOnce(out c) : -1;
            if (c != null) { try { c.Close(); } catch { } }
            if (val > 0) { Emit(val); return 0; }
            return 2;
        }
        catch
        {
            return 1;
        }
    }
}
