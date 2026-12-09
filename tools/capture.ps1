# Captures the largest visible top-level window of a process into a PNG
# (PrintWindow with PW_RENDERFULLCONTENT, so GL/D3D content is included).
#   powershell -File capture.ps1 -ProcessId N -Out shot.png
#   -Probe "fx,fy;fx,fy": also prints "probe FX FY R G B" for pixels at fractions of the client area
#   -Screen: copy the window's client area from the screen (what is visible) instead of PrintWindow,
#            which can return a stale frame of a GL window
param([int]$ProcessId, [string]$Out, [string]$WindowClass, [string]$Probe, [switch]$Screen)
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class DurWin {
    public delegate bool EnumProc(IntPtr h, IntPtr p);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr p);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
    [DllImport("user32.dll")] public static extern int GetClassName(IntPtr h, System.Text.StringBuilder s, int n);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    public static List<IntPtr> Windows(uint pid) {
        var list = new List<IntPtr>();
        EnumWindows((h, p) => { uint q; GetWindowThreadProcessId(h, out q); if (q == pid && IsWindowVisible(h)) list.Add(h); return true; }, IntPtr.Zero);
        return list;
    }
}
"@
$best = [IntPtr]::Zero; $area = 0; $minimized = 0
foreach ($h in [DurWin]::Windows([uint32]$ProcessId)) {
    if ($WindowClass) {
        $candidate = New-Object System.Text.StringBuilder 128
        [void][DurWin]::GetClassName($h, $candidate, 128)
        if ($candidate.ToString() -ne $WindowClass) { continue }
    }
    # a minimized window (a full-screen player loses focus) has no client area to capture
    if ([DurWin]::IsIconic($h)) { $minimized++; continue }
    $r = New-Object DurWin+RECT; [void][DurWin]::GetClientRect($h, [ref]$r)
    $a = ($r.R - $r.L) * ($r.B - $r.T)
    if ($a -gt $area) { $area = $a; $best = $h; $w = $r.R - $r.L; $hh = $r.B - $r.T }
}
if ($best -eq [IntPtr]::Zero) {
    if ($minimized) { "no visible window: $minimized window(s) minimized (focus lost?)" } else { "no visible window" }
    exit 1
}
$cls = New-Object System.Text.StringBuilder 128; [void][DurWin]::GetClassName($best, $cls, 128)
$bmp = New-Object System.Drawing.Bitmap $w, $hh
$g = [System.Drawing.Graphics]::FromImage($bmp)
if ($Screen) {
    $o = New-Object DurWin+POINT; [void][DurWin]::ClientToScreen($best, [ref]$o)
    $g.CopyFromScreen($o.X, $o.Y, 0, 0, (New-Object System.Drawing.Size $w, $hh)); $g.Dispose()
} else {
    $hdc = $g.GetHdc(); [void][DurWin]::PrintWindow($best, $hdc, 3); $g.ReleaseHdc($hdc); $g.Dispose()
}
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
# a rough content check: distinct colours on a coarse grid
$colors = @{}
for ($x = 0; $x -lt $w; $x += [Math]::Max(1, [int]($w / 40))) { for ($y = 0; $y -lt $hh; $y += [Math]::Max(1, [int]($hh / 30))) { $colors[$bmp.GetPixel($x, $y).ToArgb()] = 1 } }
if ($Probe) {
    foreach ($pt in $Probe.Split(';')) {
        $f = $pt.Split(','); $px = [int]([double]$f[0] * ($w - 1)); $py = [int]([double]$f[1] * ($hh - 1))
        $c = $bmp.GetPixel($px, $py); "probe {0} {1} {2} {3} {4}" -f $f[0], $f[1], $c.R, $c.G, $c.B
    }
}
$bmp.Dispose()
"captured {0} ({1}x{2}, class {3}), {4} distinct colours on a 40x30 grid" -f $Out, $w, $hh, $cls, $colors.Count
