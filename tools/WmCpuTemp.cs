using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Security.Principal;
using System.Threading;
using LibreHardwareMonitor.Hardware;

// WallMotion CPU 温度辅助程序：通过 LibreHardwareMonitor 读取 CPU 封装温度，
// 向标准输出打印一个摄氏度数值（如 50.6），失败时不输出内容并返回非 0。
// 若当前进程没有管理员权限（内核驱动加载需要），会自动以管理员身份重启自身，
// 把结果写入临时文件后再输出到标准输出。
class WmCpuTemp
{
    static bool IsAdmin()
    {
        try
        {
            using (WindowsIdentity id = WindowsIdentity.GetCurrent())
                return new WindowsPrincipal(id).IsInRole(WindowsBuiltInRole.Administrator);
        }
        catch { return false; }
    }

    static double ReadTemp()
    {
        double val = -1;
        double fallback = -1;
        Computer c = new Computer();
        c.IsCpuEnabled = true;
        c.Open();
        for (int k = 0; k < 4 && val <= 0; ++k)
        {
            Thread.Sleep(250);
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
        }
        c.Close();
        if (val <= 0) val = fallback;
        return val;
    }

    static int Main(string[] args)
    {
        try
        {
            string outFile = null;
            for (int i = 0; i + 1 < args.Length; ++i)
                if (args[i] == "--out") outFile = args[i + 1];

            if (!IsAdmin() && string.IsNullOrEmpty(outFile))
            {
                string tmp = Path.Combine(Path.GetTempPath(), "wmcp_" + Guid.NewGuid().ToString("N") + ".tmp");
                string self = Assembly.GetExecutingAssembly().Location;
                ProcessStartInfo psi = new ProcessStartInfo(self, "--out \"" + tmp + "\"");
                psi.UseShellExecute = true;
                psi.Verb = "runas";
                psi.WindowStyle = ProcessWindowStyle.Hidden;
                try
                {
                    using (Process p = Process.Start(psi))
                    {
                        if (p != null) p.WaitForExit(6000);
                    }
                }
                catch { return 3; }
                if (File.Exists(tmp))
                {
                    string txt = File.ReadAllText(tmp).Trim();
                    try { File.Delete(tmp); } catch { }
                    if (txt.Length > 0) { Console.WriteLine(txt); return 0; }
                }
                return 4;
            }

            double val = ReadTemp();
            if (val <= 0) return 2;
            string s = val.ToString("0.0", CultureInfo.InvariantCulture);
            if (!string.IsNullOrEmpty(outFile))
            {
                try { File.WriteAllText(outFile, s); } catch { return 5; }
            }
            Console.WriteLine(s);
            return 0;
        }
        catch
        {
            return 1;
        }
    }
}
