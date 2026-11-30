# What the sandbox foobar2000 is made of right now, for the state audit: with -Counters
# one line "pid pagefaults cpu-seconds"; else its loaded modules ("module <name>") and
# its threads' names ("thread <description or start module>"), sorted. Read-only.
param([string]$Like = '*fb2k-helper*', [switch]$Counters)
$p = Get-Process foobar2000 -ErrorAction SilentlyContinue | Where-Object { $_.Path -like $Like } | Select-Object -First 1
if (-not $p) { 'gone'; exit }
if ($Counters) {
  $faults = (Get-CimInstance Win32_Process -Filter "ProcessId=$($p.Id)").PageFaults
  '{0} {1} {2:F3}' -f $p.Id, $faults, $p.TotalProcessorTime.TotalSeconds
  exit
}
Add-Type -Namespace Foc -Name Threads -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern IntPtr OpenThread(uint access, bool inherit, uint id);
[DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr handle);
[DllImport("kernel32.dll", CharSet = CharSet.Unicode)] public static extern int GetThreadDescription(IntPtr thread, out IntPtr text);
[DllImport("kernel32.dll")] public static extern IntPtr LocalFree(IntPtr memory);
'@
$p.Modules | ForEach-Object { 'module ' + $_.ModuleName.ToLowerInvariant() } | Sort-Object
$names = foreach ($thread in $p.Threads) {
  $name = ''
  $handle = [Foc.Threads]::OpenThread(0x1000, $false, [uint32]$thread.Id)  # THREAD_QUERY_LIMITED_INFORMATION
  if ($handle -ne [IntPtr]::Zero) {
    $text = [IntPtr]::Zero
    if ([Foc.Threads]::GetThreadDescription($handle, [ref]$text) -ge 0 -and $text -ne [IntPtr]::Zero) {
      $name = [Runtime.InteropServices.Marshal]::PtrToStringUni($text)
      [void][Foc.Threads]::LocalFree($text)
    }
    [void][Foc.Threads]::CloseHandle($handle)
  }
  if ($name) { 'thread ' + $name } else { 'thread (unnamed)' }
}
$names | Sort-Object
