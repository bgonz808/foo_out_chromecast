# Starts a program on a desktop of its own (made if it does not exist): a desktop that is
# never shown or composed, as the user's is while the screen is locked or the display
# sleeps. Nothing on the user's own desktop changes.
# -Hold <seconds>: only keeps the desktop open that long (so that it cannot vanish while a
# program on it is starting).
param([string]$Desktop, [string]$Exe = "", [string]$Arguments = "", [int]$Hold = 0)
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class HiddenDesk {
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
  struct Startup {
    public int cb; public IntPtr lpReserved; public IntPtr lpDesktop; public IntPtr lpTitle;
    public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
    public short wShowWindow, cbReserved2; public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError;
  }
  [StructLayout(LayoutKind.Sequential)]
  struct Process { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }
  [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
  static extern IntPtr CreateDesktopW(string name, IntPtr device, IntPtr mode, int flags, uint access, IntPtr security);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
  static extern bool CreateProcessW(string app, System.Text.StringBuilder command, IntPtr pa, IntPtr ta, bool inherit,
                                    int flags, IntPtr env, string directory, ref Startup startup, out Process process);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  [DllImport("kernel32.dll")] static extern uint SetErrorMode(uint mode);
  [DllImport("user32.dll")] static extern uint WaitForInputIdle(IntPtr process, uint milliseconds);
  [DllImport("user32.dll", SetLastError = true)] static extern bool CloseDesktop(IntPtr desk);
  public static string HoldOpen(string desktop, int seconds) {
    IntPtr desk = CreateDesktopW(desktop, IntPtr.Zero, IntPtr.Zero, 0, 0x10000000, IntPtr.Zero);
    if (desk == IntPtr.Zero) return "desktop failed: " + Marshal.GetLastWin32Error();
    System.Threading.Thread.Sleep(seconds * 1000);
    CloseDesktop(desk);
    return "held " + desktop + " for " + seconds + " s";
  }

  public static string Start(string desktop, string exe, string arguments, string directory) {
    const uint GenericAll = 0x10000000;
    IntPtr desk = CreateDesktopW(desktop, IntPtr.Zero, IntPtr.Zero, 0, GenericAll, IntPtr.Zero);
    if (desk == IntPtr.Zero) return "desktop failed: " + Marshal.GetLastWin32Error();
    Startup startup = new Startup();
    startup.cb = Marshal.SizeOf(typeof(Startup));
    startup.lpDesktop = Marshal.StringToHGlobalUni("WinSta0\\" + desktop);
    Process process;
    SetErrorMode(0x0001 | 0x0002);  // SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX: no dialogs
    var command = new System.Text.StringBuilder("\"" + exe + "\" " + arguments);
    bool ok = CreateProcessW(null, command, IntPtr.Zero, IntPtr.Zero, false, 0, IntPtr.Zero, directory, ref startup, out process);
    int error = Marshal.GetLastWin32Error();
    Marshal.FreeHGlobal(startup.lpDesktop);
    if (!ok) return "start failed: " + error;
    WaitForInputIdle(process.hProcess, 15000);  // started (or gone) before the desktop handle closes
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return "started " + process.dwProcessId + " on " + desktop;
  }
}
'@
if ($Hold -gt 0) { [HiddenDesk]::HoldOpen($Desktop, $Hold) } else { [HiddenDesk]::Start($Desktop, $Exe, $Arguments, (Split-Path $Exe)) }
