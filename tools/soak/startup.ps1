# How long the sandbox foobar2000 takes to start: from its process's own start time
# until it has settled - the first second in which it uses under -Quiet ms of processor
# time - and how much processor time, how many page faults and how many modules that
# took. One line: "seconds cpu_seconds page_faults modules".
# "none" if it does not appear within -Wait seconds. Read-only; run it right after the
# player was launched.
param([string]$Like = '*fb2k-helper*', [int]$Wait = 60, [int]$Quiet = 15)
$deadline = (Get-Date).AddSeconds($Wait)
$p = $null
while (-not $p -and (Get-Date) -lt $deadline) {
  $p = Get-Process foobar2000 -ErrorAction SilentlyContinue | Where-Object { $_.Path -like $Like } | Select-Object -First 1
  if (-not $p) { Start-Sleep -Milliseconds 50 }
}
if (-not $p) { 'none'; exit }
$slice = 250
$needed = [int](1000 / $slice)   # quiet slices in a row: a second
$calm = 0   # (not $quiet: PowerShell's names ignore case, and -Quiet is the parameter)
$last = $p.TotalProcessorTime.TotalMilliseconds
$settled = $null
while ((Get-Date) -lt $deadline) {
  Start-Sleep -Milliseconds $slice
  $p.Refresh()
  if ($p.HasExited) { 'none'; exit }
  $now = $p.TotalProcessorTime.TotalMilliseconds
  $used = $now - $last
  $last = $now
  if ($used * $needed -lt $Quiet) { $calm++ } else { $calm = 0; $settled = $null }
  if ($calm -eq 1) { $settled = @{ at = Get-Date; cpu = $now } }
  if ($calm -ge $needed) { break }
}
if (-not $settled) { 'none'; exit }
$faults = (Get-CimInstance Win32_Process -Filter "ProcessId=$($p.Id)").PageFaults
'{0:F2} {1:F2} {2} {3}' -f ($settled.at - $p.StartTime).TotalSeconds, ($settled.cpu / 1000), $faults, $p.Modules.Count
