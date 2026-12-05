param([ValidateSet('host','client')][string]$Role)
# Launches one local test copy and brings its window to the front.
Add-Type @'
using System; using System.Runtime.InteropServices;
public class HcWin { [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h,int c);
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h); }
'@ -ErrorAction SilentlyContinue
if ($Role -eq 'host') { $exe = "D:\ModDev\HoneyCultTest\Honey, I Joined a Cult.exe"; $dir = "D:\ModDev\HoneyCultTest" }
else {
    $dir = "D:\ModDev\HoneyCultTest2"
    Copy-Item "$dir\Honey, I Joined a Cult.exe" "$dir\HoneyCoopClient.exe" -Force
    $exe = "$dir\HoneyCoopClient.exe"
}
$p = Start-Process $exe -WorkingDirectory $dir -PassThru
Start-Sleep 26
$q = Get-Process -Id $p.Id -ErrorAction SilentlyContinue
if (-not $q) { "$Role DIED exit=0x{0:X}" -f $p.ExitCode; exit 1 }
[HcWin]::ShowWindow($q.MainWindowHandle, 9) | Out-Null
[HcWin]::SetForegroundWindow($q.MainWindowHandle) | Out-Null
"$Role pid=$($p.Id) title=$($q.MainWindowTitle)"
