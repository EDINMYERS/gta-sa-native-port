# Saves a PNG of the running game window as it appears on screen (window contents, not the game's internal
# frame buffer), so window-level output (aspect ratio, letterbox crop, overlays) can be checked.
# Usage: Capture-GameWindow.ps1 -Out C:\path\shot.png
param([string]$Out = (Join-Path $PSScriptRoot "window_$(Get-Date -Format HHmmss).png"))
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class GameWin {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
'@
[void][GameWin]::SetProcessDPIAware()
$p = Get-Process gta_sa_native -ErrorAction Stop | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if (-not $p) { throw 'gta_sa_native has no window' }
$h = $p.MainWindowHandle
[void][GameWin]::SetForegroundWindow($h)
Start-Sleep -Milliseconds 300
$r = New-Object GameWin+RECT; [void][GameWin]::GetClientRect($h, [ref]$r)
$pt = New-Object GameWin+POINT; [void][GameWin]::ClientToScreen($h, [ref]$pt)
$w = $r.R - $r.L; $hgt = $r.B - $r.T
$bmp = New-Object Drawing.Bitmap $w, $hgt
$g = [Drawing.Graphics]::FromImage($bmp)
$g.CopyFromScreen($pt.X, $pt.Y, 0, 0, (New-Object Drawing.Size $w, $hgt))
$bmp.Save($Out, [Drawing.Imaging.ImageFormat]::Png); $g.Dispose(); $bmp.Dispose()
"$Out ${w}x$hgt"
