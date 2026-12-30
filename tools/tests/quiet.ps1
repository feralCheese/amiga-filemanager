# Tests must not take the user's keyboard: the emulated keyboard and mouse are
# unplugged (keys come from inside the Amiga), and when a new WinUAE window
# comes to the front, the window that was there before gets it back.
Add-Type @"
using System; using System.Runtime.InteropServices;
public class Front {
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] static extern bool AttachThreadInput(uint a, uint b, bool on);
  [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
  public static uint Pid(IntPtr h) { uint p; GetWindowThreadProcessId(h, out p); return p; }
  public static void Give(IntPtr h) {
    uint d, t = GetWindowThreadProcessId(GetForegroundWindow(), out d), me = GetCurrentThreadId();
    AttachThreadInput(me, t, true); SetForegroundWindow(h); AttachThreadInput(me, t, false);
  }
}
"@
$script:userWindow = [Front]::GetForegroundWindow()
function Restore-Focus([int[]]$Ours) {
	$f = [Front]::GetForegroundWindow()
	if ($f -eq [IntPtr]::Zero) { return }
	if ($Ours -contains [int][Front]::Pid($f)) { if ($script:userWindow -ne [IntPtr]::Zero) { [Front]::Give($script:userWindow) } }
	elseif ((Get-Process -Id ([Front]::Pid($f)) -ErrorAction SilentlyContinue).ProcessName -notlike 'winuae*') { $script:userWindow = $f }
}
$quietCfg = 'keyboard_connected=false', 'magic_mouse=false', 'win32.active_capture_automatically=false', 'win32.start_not_captured=true', 'win32.active_not_captured=true'
$quietDrop = '^(keyboard_connected|magic_mouse|win32\.active_capture_automatically|win32\.start_not_captured|win32\.active_not_captured)='
