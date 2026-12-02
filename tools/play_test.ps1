# Interaction test: starts the game, waits, performs clicks (fractions of the
# client area) with screenshots after each, then closes the game.
#   powershell -File play_test.ps1 -Game AmongUs -Wait 25 -Clicks "0.62,0.79;0.5,0.5" [-Pause 3]
param([string]$Game = "AmongUs", [int]$Wait = 25, [string]$Clicks = "", [int]$Pause = 3,
      [string]$PlayerArgs = "-screen-fullscreen 0 -screen-width 1280 -screen-height 720")
$root = Split-Path $PSScriptRoot -Parent
$run = "$root\run\$Game"
Add-Type @"
using System; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class DurInput {
    public delegate bool EnumProc(IntPtr h, IntPtr p);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr p);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint dx, uint dy, uint d, UIntPtr e);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint f);
    public struct RECT { public int L, T, R, B; }
    public struct POINT { public int X, Y; }
    public static IntPtr FindMain(uint pid) {
        IntPtr best = IntPtr.Zero; int area = 0;
        EnumWindows((h, p) => { uint q; GetWindowThreadProcessId(h, out q);
            if (q == pid && IsWindowVisible(h)) { RECT r; GetClientRect(h, out r); int a = (r.R - r.L) * (r.B - r.T); if (a > area) { area = a; best = h; } }
            return true; }, IntPtr.Zero);
        return best;
    }
}
"@
$log = "$run\player.log"
Remove-Item $log, "$run\unityrecomp_recomp.log" -ErrorAction SilentlyContinue
$p = Start-Process -FilePath "$run\$Game.exe" -ArgumentList "-logFile `"$log`" $PlayerArgs" -WorkingDirectory $run -PassThru
Start-Sleep -Seconds $Wait
$n = 0
& powershell -ExecutionPolicy Bypass -File "$root\tools\capture.ps1" -ProcessId $p.Id -Out "$run\test_0.png"
foreach ($c in ($Clicks -split ";" | Where-Object { $_ })) {
    if ($p.HasExited) { "game exited: $($p.ExitCode)"; break }
    $n++
    $fx, $fy = $c -split ","
    $h = [DurInput]::FindMain([uint32]$p.Id)
    [void][DurInput]::SetForegroundWindow($h)
    $r = New-Object DurInput+RECT; [void][DurInput]::GetClientRect($h, [ref]$r)
    # bring the game window on top (no focus rights needed), then real input:
    # Unity reads the cursor position from the system cursor
    [void][DurInput]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 0x0003)   # HWND_TOPMOST, NOMOVE|NOSIZE
    $pt = New-Object DurInput+POINT; $pt.X = [int]($r.R * [double]$fx); $pt.Y = [int]($r.B * [double]$fy)
    [void][DurInput]::ClientToScreen($h, [ref]$pt)
    [void][DurInput]::SetCursorPos($pt.X, $pt.Y); Start-Sleep -Milliseconds 300
    [DurInput]::mouse_event(0x0002, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 150
    [DurInput]::mouse_event(0x0004, 0, 0, 0, [UIntPtr]::Zero)
    "click $n at $fx,$fy"
    Start-Sleep -Seconds $Pause
    & powershell -ExecutionPolicy Bypass -File "$root\tools\capture.ps1" -ProcessId $p.Id -Out "$run\test_$n.png"
}
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force; "closed after test" } else { "game exited: $($p.ExitCode)" }
Get-Content "$run\unityrecomp_recomp.log" -ErrorAction SilentlyContinue | Select-String "FATAL|engine compat" | Select-Object -Last 3
