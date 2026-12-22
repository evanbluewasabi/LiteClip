# Startup check, on a separate hidden desktop (nothing appears on the user's screen, no focus is
# taken). Every way LiteClip can start must end in something visible: its window or a message.
# Usage: startup-check.ps1 -Exe <LiteClip.exe> [-Setup <Setup.exe>] -Work <empty folder>
param([Parameter(Mandatory = $true)][string]$Exe, [string]$Setup = '', [Parameter(Mandatory = $true)][string]$Work)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.IO; using System.Runtime.InteropServices; using System.Text; using System.Threading;
public static class StartupCheck {
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct SI { public int cb; public string r, desk, title; public int x, y, xs, ys, xc, yc, fa, flags; public short sw, cb2; public IntPtr r2, i, o, e; }
  [StructLayout(LayoutKind.Sequential)] public struct PI { public IntPtr p, t; public int pid, tid; }
  delegate bool EP(IntPtr h, IntPtr l);
  [DllImport("user32", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr CreateDesktopW(string n, IntPtr a, IntPtr b, int f, uint acc, IntPtr s);
  [DllImport("user32")] static extern bool EnumDesktopWindows(IntPtr d, EP f, IntPtr l);
  [DllImport("user32")] static extern bool EnumChildWindows(IntPtr d, EP f, IntPtr l);
  [DllImport("user32", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32", CharSet = CharSet.Unicode)] static extern int InternalGetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("user32")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32")] static extern int GetWindowThreadProcessId(IntPtr h, out int p);
  [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool CreateProcessW(string a, StringBuilder c, IntPtr p, IntPtr t, bool i, uint f, IntPtr e, string d, ref SI s, out PI o);
  [DllImport("kernel32")] static extern int WaitForSingleObject(IntPtr h, int ms);
  [DllImport("kernel32")] static extern bool GetExitCodeProcess(IntPtr h, out uint c);
  [DllImport("kernel32")] static extern IntPtr CreateRemoteThread(IntPtr p, IntPtr a, IntPtr s, IntPtr start, IntPtr arg, uint f, IntPtr id);
  [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr GetModuleHandleW(string n);
  [DllImport("kernel32", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr m, string n);
  [DllImport("ntdll")] static extern int NtSuspendProcess(IntPtr p);
  static IntPtr desk; static int failures; static readonly object gate = new object(); static readonly List<int> started = new List<int>();
  static PI Start(string exe, string args) {
    var s = new SI(); s.cb = Marshal.SizeOf(typeof(SI)); s.desk = "WinSta0\\LiteClipStartupCheck"; PI o;
    if (!CreateProcessW(exe, new StringBuilder("\"" + exe + "\" " + args), IntPtr.Zero, IntPtr.Zero, false, 0, IntPtr.Zero, null, ref s, out o)) throw new Exception("start failed: " + Marshal.GetLastWin32Error());
    lock (gate) started.Add(o.pid); return o; }
  static string Text(IntPtr h) { var s = new StringBuilder(2048); InternalGetWindowText(h, s, 2048); return s.ToString(); }
  // Class and texts of the first visible window of a class (or of a process), or null.
  static string Find(int pid, string cls) { string r = null; EnumDesktopWindows(desk, (h, l) => { int p; GetWindowThreadProcessId(h, out p); var c = new StringBuilder(128); GetClassNameW(h, c, 128);
    if ((pid != 0 && p != pid) || c.ToString() != cls || !IsWindowVisible(h)) return true; var t = Text(h); EnumChildWindows(h, (k, x) => { t += " | " + Text(k); return true; }, IntPtr.Zero); r = t; return false; }, IntPtr.Zero); return r; }
  static string WaitWindow(int pid, string cls, int ms) { var w = Stopwatch.StartNew(); while (w.ElapsedMilliseconds < ms) { var r = Find(pid, cls); if (r != null) return r; Thread.Sleep(50); } return null; }
  static uint Exit(PI p, int ms) { if (WaitForSingleObject(p.p, ms) != 0) return 259; uint c; GetExitCodeProcess(p.p, out c); return c; }
  static void Check(bool ok, string what) { lock (gate) { Console.WriteLine("  [" + (ok ? "ok" : "FAIL") + "] " + what); if (!ok) failures++; } }
  static string Dir(string work, string n) { var d = Path.Combine(work, n); Directory.CreateDirectory(d); return d; }
  static string Data(string d) { return "--config-dir \"" + d + "\""; }
  static string MutexName(string dir) { ulong h = 1469598103934665603UL; foreach (char c in dir.ToLowerInvariant()) unchecked { h ^= c; h *= 1099511628211UL; } return "Local\\LiteClip-" + ((h & 0x7fffffff) | 1); }
  const string Main = "LiteClipMainWindow", Box = "#32770";
  static void Fresh(string exe, string work) { var d = Data(Dir(work, "fresh")); var a = Start(exe, d);
    Check(WaitWindow(a.pid, Main, 15000) != null, "first start with no settings shows the window");
    var b = Start(exe, d); Check(Exit(b, 8000) == 0 && Exit(a, 0) == 259, "second start hands over to the running copy"); }
  static void Frozen(string exe, string work) { var d = Data(Dir(work, "frozen")); var a = Start(exe, d);
    bool up = WaitWindow(a.pid, Main, 15000) != null; NtSuspendProcess(a.p); var b = Start(exe, d); var m = WaitWindow(b.pid, Box, 25000);
    Check(up && m != null && m.Contains("not responding"), "a frozen copy: the next start says so instead of exiting silently"); }
  static void Closing(string exe, string work) { var dir = Dir(work, "closing"); bool n; var m = new Mutex(true, MutexName(dir), out n);
    var b = Start(exe, Data(dir)); Thread.Sleep(2500); bool waited = Exit(b, 0) == 259 && Find(b.pid, Main) == null; m.ReleaseMutex();
    Check(n && waited && WaitWindow(b.pid, Main, 15000) != null, "a copy that is still closing: the next start waits, then opens"); m.Dispose(); }
  // A thread that hits an unhandled exception (a system DLL has the same address in every process).
  static void Crash(string exe, string work) { var dir = Dir(work, "crash"); var a = Start(exe, Data(dir)); bool up = WaitWindow(a.pid, Main, 15000) != null;
    CreateRemoteThread(a.p, IntPtr.Zero, IntPtr.Zero, GetProcAddress(GetModuleHandleW("kernel32.dll"), "DebugBreak"), IntPtr.Zero, 0, IntPtr.Zero); var m = WaitWindow(a.pid, Box, 15000); var log = Path.Combine(dir, "logs\\crash.log");
    Check(up && m != null && m.Contains("unexpected error") && File.Exists(log), "a crash shows a message and writes crash.log"); }
  static void Wizard(string setup, string work) { Start(setup, "/TESTMODE=1 /DIR=\"" + Path.Combine(work, "app") + "\"");
    Check(WaitWindow(0, "TWizardForm", 30000) != null, "Setup shows its wizard window"); }
  public static int Run(string exe, string setup, string work) {
    desk = CreateDesktopW("LiteClipStartupCheck", IntPtr.Zero, IntPtr.Zero, 0, 0x10000000, IntPtr.Zero); if (desk == IntPtr.Zero) throw new Exception("CreateDesktop failed");
    var jobs = new List<Action> { () => Fresh(exe, work), () => Frozen(exe, work), () => Closing(exe, work), () => Crash(exe, work) }; if (setup != "") jobs.Add(() => Wizard(setup, work));
    var threads = new List<Thread>(); foreach (var j in jobs) { var job = j; var t = new Thread(() => { try { job(); } catch (Exception e) { Check(false, e.Message); } }); t.Start(); threads.Add(t); }
    foreach (var t in threads) t.Join();
    // End what this check started: its own processes and Setup's helper process on this desktop.
    EnumDesktopWindows(desk, (h, l) => { int p; GetWindowThreadProcessId(h, out p); var c = new StringBuilder(128); GetClassNameW(h, c, 128); if (c.ToString() == "TWizardForm") started.Add(p); return true; }, IntPtr.Zero);
    foreach (var p in started) try { Process.GetProcessById(p).Kill(); } catch { }
    return failures; }
}
'@
exit [StartupCheck]::Run($Exe, $Setup, $Work)
