param([Parameter(Mandatory)][int]$ProcessId)
# Restores and focuses the main window of a process (for local co-op testing).
Add-Type @'
using System; using System.Runtime.InteropServices;
public class HcFocus { [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h,int c);
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h); }
'@ -ErrorAction SilentlyContinue
$p = Get-Process -Id $ProcessId
[HcFocus]::ShowWindow($p.MainWindowHandle, 9) | Out-Null
[HcFocus]::SetForegroundWindow($p.MainWindowHandle) | Out-Null
"focused $ProcessId"
