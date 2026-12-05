param([Parameter(Mandatory)][int]$ProcessId)
# Brings a game copy's own window to the front (for local co-op testing) and keeps Aurie's console hidden.
Add-Type @'
using System; using System.Text; using System.Runtime.InteropServices;
public class HcFocus2 {
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, IntPtr l);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr GetWindow(IntPtr h, uint cmd);
  public static string Run(uint target) {
    IntPtr game = IntPtr.Zero;
    EnumWindows((h, l) => {
      uint p; GetWindowThreadProcessId(h, out p);
      if (p != target) return true;
      var sb = new StringBuilder(64); GetClassName(h, sb, 64);
      if (sb.ToString() == "ConsoleWindowClass") { ShowWindow(h, 0); return true; }
      if (IsWindowVisible(h) && GetWindow(h, 4) == IntPtr.Zero && game == IntPtr.Zero) game = h;
      return true;
    }, IntPtr.Zero);
    if (game == IntPtr.Zero) return "no game window";
    ShowWindow(game, 6); ShowWindow(game, 9); SetForegroundWindow(game);
    return "focused";
  }
}
'@ -ErrorAction SilentlyContinue
[HcFocus2]::Run([uint32]$ProcessId) + " $ProcessId"
