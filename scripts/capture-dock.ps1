# usage: powershell -NoProfile -File scripts/capture-dock.ps1 <obsPid> <out.png>
# Captures the floating "Livestage" dock window of the given OBS process with PrintWindow
# (works even when the window is covered). Read-only apart from writing the picture.
param([int]$ObsPid, [string]$Out)
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public class DS {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
}
"@
[DS]::SetProcessDPIAware() | Out-Null
$p = Get-Process -Id $ObsPid
$win = [System.Windows.Automation.AutomationElement]::FromHandle($p.MainWindowHandle)
$all = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.Condition]::TrueCondition)
$seed = $null
foreach ($e in $all) {
  $n = $e.Current.Name
  # name built from code points so this script stays ASCII-only
  if ($n.Length -eq 4 -and [int]$n[0] -eq 0x8FDE -and [int]$n[1] -eq 0x63A5) { $seed = $e; break }
}
if (-not $seed) { Write-Output "dock not found in the accessibility tree"; exit 1 }
# walk up to the dock's own top-level window
$walker = [System.Windows.Automation.TreeWalker]::ControlViewWalker
$cur = $seed; $prev = $seed
while ($cur) {
  $prev = $cur
  $cur = $walker.GetParent($cur)
  if ($cur -eq [System.Windows.Automation.AutomationElement]::RootElement) { break }
  if ($cur.Current.NativeWindowHandle -eq $p.MainWindowHandle.ToInt64()) { break }
}
$hwnd = [IntPtr]$prev.Current.NativeWindowHandle
$r = New-Object DS+RECT; [DS]::GetWindowRect($hwnd, [ref]$r) | Out-Null
$sb = New-Object System.Text.StringBuilder 256; [void][DS]::GetWindowText($hwnd, $sb, 256)
$w = $r.R - $r.L; $h = $r.B - $r.T
Write-Output "dock window '$($sb.ToString())' class=$($prev.Current.ClassName) rect=$($r.L),$($r.T) ${w}x${h}"
$bmp = New-Object System.Drawing.Bitmap $w, $h
$g = [System.Drawing.Graphics]::FromImage($bmp)
$hdc = $g.GetHdc(); $ok = [DS]::PrintWindow($hwnd, $hdc, 2); $g.ReleaseHdc($hdc); $g.Dispose()
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose()
Write-Output "captured printwindow=$ok -> $Out"
