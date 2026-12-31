using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Security.Principal;
using System.Threading;
using LibreHardwareMonitor.Hardware;

// WallMotion CPU 温度辅助程序（通过 LibreHardwareMonitor + WinRing0 驱动读取 CPU 封装温度）
//
// 默认：读取一次并打印温度（如 50.6），失败返回非 0。
// --serve --parent <pid>：常驻模式，驱动只加载一次，每秒向标准输出打印一行温度。
// --install：以管理员身份注册并启动 WinRing0 内核驱动服务（R0WmCpuTemp，开机自启）。
// 驱动服务只需安装一次；之后主程序以普通权限即可直接读取温度，不再反复弹 UAC。
class WmCpuTemp
{
    const string ServiceName = "R0WmCpuTemp";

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

    static string DriverPath()
    {
        return Path.Combine(Path.GetDirectoryName(SelfPath()), "WmCpuTemp.sys");
    }

    static int RunHidden(string exe, string args, out string output)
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
                if (!p.WaitForExit(6000))
                {
                    try { p.Kill(); } catch { }
                    return -2;
                }
                return p.ExitCode;
            }
        }
        catch { return -1; }
    }

    // 注册持久驱动服务（需管理员）：start= auto，重启后自动加载。
    // 驱动文件另存到 ProgramData，避免被 LHM 在临时安装/卸载时删除。
    static bool EnsureDriver()
    {
        string src = DriverPath();
        string dataDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "3A WallMotion");
        string drv = Path.Combine(dataDir, "WmCpuTemp.sys");
        if (File.Exists(src))
        {
            try { Directory.CreateDirectory(dataDir); } catch { }
            try { File.Copy(src, drv, true); } catch { if (!File.Exists(drv)) return false; }
        }
        else if (!File.Exists(drv))
        {
            return false;
        }
        string sc = Path.Combine(Environment.SystemDirectory, "sc.exe");
        string outText;
        int q = RunHidden(sc, "query " + ServiceName, out outText);
        string quoted = "binPath= \"" + drv + "\"";
        if (q == 0)
        {
            RunHidden(sc, "config " + ServiceName + " type= kernel start= auto " + quoted, out outText);
        }
        else
        {
            int c = RunHidden(sc, "create " + ServiceName + " type= kernel start= auto " + quoted, out outText);
            if (c != 0) return false;
        }
        RunHidden(sc, "start " + ServiceName, out outText);
        bool running = false;
        QueryDriver(out running);
        return running;
    }

    static bool QueryDriver(out bool running)
    {
        string sc = Path.Combine(Environment.SystemDirectory, "sc.exe");
        string outText;
        int q = RunHidden(sc, "query " + ServiceName, out outText);
        running = q == 0 && outText != null && outText.IndexOf("RUNNING", StringComparison.OrdinalIgnoreCase) >= 0;
        return q == 0;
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
            if (k > 0) Thread.Sleep(200);
            try { val = PickTemp(c); } catch { }
        }
        return val;
    }

    static double ReadOnce(out Computer c)
    {
        c = null;
        try
        {
            c = new Computer();
            c.IsCpuEnabled = true;
            c.Open();
        }
        catch { c = null; return -1; }
        return ReadTemp(c);
    }

    static double ParseTempText(string txt)
    {
        if (string.IsNullOrEmpty(txt)) return -1;
        double v;
        if (double.TryParse(txt.Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out v))
            return (v > 0 && v < 150) ? v : -1;
        return -1;
    }

    // 以管理员身份执行 --install 注册持久驱动服务；成功后返回 true。
    // 注意：提权进程里不能再用 LHM 读温度（它关闭时会尝试卸载/删除驱动服务），
    // 温度读取由调用方在普通权限进程里完成（普通权限下 LHM 无法删除已安装的服务）。
    static bool ElevateInstall()
    {
        string tmp = Path.Combine(Path.GetTempPath(), "wmcp_" + Guid.NewGuid().ToString("N") + ".tmp");
        ProcessStartInfo psi = new ProcessStartInfo(SelfPath(), "--install --out \"" + tmp + "\"");
        psi.UseShellExecute = true;
        psi.Verb = "runas";
        psi.WindowStyle = ProcessWindowStyle.Hidden;
        try
        {
            using (Process p = Process.Start(psi))
            {
                if (p != null) p.WaitForExit(15000);
            }
        }
        catch { return false; }
        bool ok = false;
        try
        {
            if (File.Exists(tmp))
            {
                ok = File.ReadAllText(tmp).Trim() == "OK";
                try { File.Delete(tmp); } catch { }
            }
        }
        catch { }
        return ok;
    }

    static void Emit(double val, string outFile)
    {
        string s = val.ToString("0.0", CultureInfo.InvariantCulture);
        if (!string.IsNullOrEmpty(outFile))
        {
            try { File.WriteAllText(outFile, s); } catch { }
        }
        Console.WriteLine(s);
        try { Console.Out.Flush(); } catch { }
    }

    static int RunInstall(string outFile)
    {
        if (!IsAdmin()) return 3;
        if (!EnsureDriver()) return 2;
        if (!string.IsNullOrEmpty(outFile))
        {
            try { File.WriteAllText(outFile, "OK"); } catch { return 5; }
        }
        Console.WriteLine("OK");
        try { Console.Out.Flush(); } catch { }
        return 0;
    }

    static bool ParentAlive(int pid)
    {
        if (pid <= 0) return true;
        try
        {
            using (Process p = Process.GetProcessById(pid)) return !p.HasExited;
        }
        catch { return false; }
    }

    static int RunServe(int parentPid)
    {
        // 首次使用：普通权限读不到（驱动未安装）时只提权一次来注册驱动服务
        Computer c = null;
        double val = -1;
        bool running = false;
        QueryDriver(out running);
        if (running) val = ReadOnce(out c);
        if (val <= 0)
        {
            if (c != null) { try { c.Close(); } catch { } c = null; }
            bool installed = IsAdmin() ? EnsureDriver() : ElevateInstall();
            if (installed)
            {
                val = ReadOnce(out c);
                if (IsAdmin() && val > 0)
                {
                    // 管理员进程里 LHM 关闭时会移除驱动服务，补装一次保持常驻
                    if (c != null) { try { c.Close(); } catch { } c = null; }
                    EnsureDriver();
                    val = ReadOnce(out c);
                }
            }
        }
        if (c == null)
        {
            try
            {
                c = new Computer();
                c.IsCpuEnabled = true;
                c.Open();
            }
            catch { c = null; }
        }
        int fails = 0;
        while (ParentAlive(parentPid))
        {
            double v = ReadTemp(c);
            if (v > 0)
            {
                fails = 0;
                Emit(v, null);
            }
            else
            {
                ++fails;
                if (fails == 3 && c != null)
                {
                    try { c.Close(); } catch { }
                    c = null;
                    try
                    {
                        c = new Computer();
                        c.IsCpuEnabled = true;
                        c.Open();
                    }
                    catch { c = null; }
                }
            }
            Thread.Sleep(1000);
        }
        if (c != null) { try { c.Close(); } catch { } }
        return 0;
    }

    static int Main(string[] args)
    {
        try
        {
            string outFile = null;
            bool serve = false, install = false;
            int parentPid = 0;
            for (int i = 0; i < args.Length; ++i)
            {
                if (args[i] == "--out" && i + 1 < args.Length) outFile = args[++i];
                else if (args[i] == "--serve") serve = true;
                else if (args[i] == "--install") install = true;
                else if (args[i] == "--parent" && i + 1 < args.Length)
                    int.TryParse(args[++i], out parentPid);
            }

            if (install) return RunInstall(outFile);
            if (serve) return RunServe(parentPid);

            Computer c = null;
            double val = -1;
            if (IsAdmin())
            {
                if (EnsureDriver())
                {
                    val = ReadOnce(out c);
                    if (c != null) { try { c.Close(); } catch { } c = null; }
                    // LHM 在管理员进程关闭时会移除服务，重新注册以保持常驻
                    EnsureDriver();
                }
            }
            else
            {
                bool running = false;
                QueryDriver(out running);
                if (running) val = ReadOnce(out c);
                if (val <= 0)
                {
                    if (c != null) { try { c.Close(); } catch { } c = null; }
                    if (ElevateInstall()) val = ReadOnce(out c);
                }
            }
            if (c != null) { try { c.Close(); } catch { } }
            if (val > 0) { Emit(val, outFile); return 0; }
            return 2;
        }
        catch
        {
            return 1;
        }
    }
}
