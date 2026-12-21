# Captures a top-level window (by class name) to a PNG using PrintWindow(PW_RENDERFULLCONTENT).
# Usage: powershell -File window-shot.ps1 -Class LiteClipMainWindow -Out shot.png [-ProcessId N]
param([string]$Class = "LiteClipMainWindow", [Parameter(Mandatory = $true)][string]$Out, [int]$ProcessId = 0)
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class ShotNative {
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, IntPtr l);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr h, System.Text.StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr v);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
}
"@
[void][ShotNative]::SetProcessDpiAwarenessContext([IntPtr](-4))
$script:found = [IntPtr]::Zero
$cb = [ShotNative+EnumProc]{ param($h, $l)
  $sb = New-Object System.Text.StringBuilder 128
  [void][ShotNative]::GetClassName($h, $sb, 128)
  $p = 0; [void][ShotNative]::GetWindowThreadProcessId($h, [ref]$p)
  if ($sb.ToString() -eq $Class -and [ShotNative]::IsWindowVisible($h) -and ($ProcessId -eq 0 -or $p -eq $ProcessId)) { $script:found = $h; return $false }
  return $true }
[void][ShotNative]::EnumWindows($cb, [IntPtr]::Zero)
if ($script:found -eq [IntPtr]::Zero) { Write-Output "NO WINDOW"; exit 2 }
$r = New-Object ShotNative+RECT
[void][ShotNative]::GetWindowRect($script:found, [ref]$r)
$w = $r.Right - $r.Left; $h = $r.Bottom - $r.Top
$bmp = New-Object System.Drawing.Bitmap $w, $h
$g = [System.Drawing.Graphics]::FromImage($bmp)
$dc = $g.GetHdc()
[void][ShotNative]::PrintWindow($script:found, $dc, 2)
$g.ReleaseHdc($dc); $g.Dispose()
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
Write-Output "SAVED $Out ${w}x${h}"
