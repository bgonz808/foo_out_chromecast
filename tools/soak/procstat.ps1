# One line of what the sandbox foobar2000 holds right now, for the leak matrix:
# private MB, working set MB, handles, threads, GDI objects, USER objects, the card's
# dedicated MB, the card's shared MB. "gone" if it is not running. Read-only.
param([string]$Like = '*fb2k-helper*')
$p = Get-Process foobar2000 -ErrorAction SilentlyContinue | Where-Object { $_.Path -like $Like } | Select-Object -First 1
if (-not $p) { 'gone'; exit }
Add-Type -Namespace Foc -Name Gui -MemberDefinition '[DllImport("user32.dll")] public static extern uint GetGuiResources(IntPtr process, uint which);'
$gdi = [Foc.Gui]::GetGuiResources($p.Handle, 0)
$user = [Foc.Gui]::GetGuiResources($p.Handle, 1)
$dedicated = 0.0
$shared = 0.0
try {
  $samples = (Get-Counter "\GPU Process Memory(pid_$($p.Id)_*)\Dedicated Usage", "\GPU Process Memory(pid_$($p.Id)_*)\Shared Usage" -ErrorAction Stop).CounterSamples
  foreach ($sample in $samples) {
    if ($sample.Path -like '*dedicated usage') { $dedicated += $sample.CookedValue } else { $shared += $sample.CookedValue }
  }
} catch { }
'{0:F1} {1:F0} {2} {3} {4} {5} {6:F0} {7:F0}' -f ($p.PrivateMemorySize64 / 1MB), ($p.WorkingSet64 / 1MB), $p.HandleCount, $p.Threads.Count, $gdi, $user, ($dedicated / 1MB), ($shared / 1MB)
