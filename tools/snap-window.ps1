# Launches an app (or uses a running PID), waits, and saves a PNG of its main window via
# PrintWindow. Used for UI verification in every phase. Usage:
#   tools\snap-window.ps1 -Exe build\win-debug\app\Unrecorded.exe -Out shot.png [-WaitSeconds 4] [-KeepOpen]
param(
    [string]$Exe,
    [int]$ProcessId = 0,
    [Parameter(Mandatory)][string]$Out,
    [int]$WaitSeconds = 4,
    [switch]$KeepOpen
)

# The type name carries a version: Add-Type can't replace a type already loaded in this session.
if (-not ('YtmSnap2' -as [type])) {
    Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @"
using System; using System.Drawing; using System.Runtime.InteropServices;
public static class YtmSnap2 {
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint f);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  public static void Save(IntPtr h, string path) { RECT r;
    // A failed call leaves r zeroed and new Bitmap(0, 0) throws "Parameter is not valid".
    if (h == IntPtr.Zero || !GetWindowRect(h, out r)) { throw new InvalidOperationException("the process has no main window to capture (hidden, tray-only, or not shown yet)"); }
    if (r.R - r.L <= 0 || r.B - r.T <= 0) { throw new InvalidOperationException("the main window has no area (minimised?)"); }
    using (var bmp = new Bitmap(r.R - r.L, r.B - r.T)) { using (var g = Graphics.FromImage(bmp)) { var dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); } bmp.Save(path); } }
}
"@
}

$proc = if ($ProcessId) { Get-Process -Id $ProcessId } else { Start-Process -FilePath $Exe -PassThru }
Start-Sleep -Seconds $WaitSeconds
$proc.Refresh()
if ($proc.HasExited) { throw "Process exited early with code $($proc.ExitCode)" }
if ($proc.MainWindowHandle -eq [IntPtr]::Zero) { throw "Process $($proc.Id) has no main window yet (hidden or tray-only); try a longer -WaitSeconds" }
[YtmSnap2]::Save($proc.MainWindowHandle, (Resolve-Path -LiteralPath (Split-Path $Out -Parent)).Path + '\' + (Split-Path $Out -Leaf))
"pid=$($proc.Id) workingSetMB=$([math]::Round($proc.WorkingSet64/1MB,1)) privateMB=$([math]::Round($proc.PrivateMemorySize64/1MB,1)) saved=$Out"
if (-not $KeepOpen) { $null = $proc.CloseMainWindow(); $null = $proc.WaitForExit(5000) }
