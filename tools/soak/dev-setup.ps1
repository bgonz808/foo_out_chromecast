# Once, as administrator: what the soak tools need that only an administrator can give.
#   1. heap stack collection (UMDH) for the sandbox foobar2000 only, matched by its full path
#      (umdh-enable.cmd); a foobar2000 anywhere else is not touched
#   2. C:\ProgramData\foo_out_chromecast-dev: only administrators and SYSTEM may write; the
#      trace script and its settings in trace\; traces and results in trace\out\, which this
#      user alone may read and delete
#   3. the scheduled task "foo_out_chromecast trace": trace\trace-task.ps1 as SYSTEM, on
#      demand only, runnable by this user without a prompt, stopped after 5 minutes
# Nothing is installed over a link or junction. dev-undo.ps1 takes all of it away.
#Requires -RunAsAdministrator
param([string]$Sandbox = (Join-Path $env:LOCALAPPDATA 'foo_out_chromecast-dev\fb2k-helper\foobar2000.exe'))
$ErrorActionPreference = 'Stop'
$base = 'C:\ProgramData\foo_out_chromecast-dev'
$root = Join-Path $base 'trace'
$out = Join-Path $root 'out'
$user = [System.Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$powershell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
if (-not (Test-Path -LiteralPath $Sandbox)) { throw "No sandbox foobar2000 at $Sandbox" }
foreach ($folder in @($base, $root, $out)) {
  if (Test-Path -LiteralPath $folder) {
    if ((Get-Item -LiteralPath $folder -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
      throw "$folder is a link or junction: nothing installed"
    }
  } else {
    New-Item -ItemType Directory -Path $folder | Out-Null
  }
}

# 1. heap stacks for the sandbox only
& cmd.exe /c "`"$PSScriptRoot\umdh-enable.cmd`" `"$Sandbox`""
if ($LASTEXITCODE -ne 0) { throw 'umdh-enable.cmd failed' }

# 2. the folders' rights: administrators and SYSTEM write; users read and run; out\ this user only
& icacls.exe $base /inheritance:r /grant:r '*S-1-5-32-544:(OI)(CI)F' '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-545:(OI)(CI)RX' | Out-Null
if ($LASTEXITCODE -ne 0) { throw "icacls failed on $base" }
& icacls.exe $out /inheritance:r /grant:r '*S-1-5-32-544:(OI)(CI)F' '*S-1-5-18:(OI)(CI)F' "*${user}:(OI)(CI)(RX,D)" | Out-Null
if ($LASTEXITCODE -ne 0) { throw "icacls failed on $out" }
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'trace-task.ps1') -Destination (Join-Path $root 'trace-task.ps1') -Force
$request = Join-Path $env:LOCALAPPDATA 'foo_out_chromecast-dev\trace-request.txt'
Set-Content -LiteralPath (Join-Path $root 'settings.txt') -Value @("request=$request", "sandbox=$Sandbox", "out=$out")

# 3. the task
$xml = @"
<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.4" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <RegistrationInfo>
    <Description>foo_out_chromecast development: one kernel-level trace on request, within fixed limits (tools\soak\trace-task.ps1).</Description>
    <SecurityDescriptor>D:P(A;;FA;;;BA)(A;;FA;;;SY)(A;;GRGX;;;$user)</SecurityDescriptor>
  </RegistrationInfo>
  <Principals>
    <Principal id="Author">
      <UserId>S-1-5-18</UserId>
      <RunLevel>HighestAvailable</RunLevel>
    </Principal>
  </Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <AllowHardTerminate>true</AllowHardTerminate>
    <StartWhenAvailable>false</StartWhenAvailable>
    <AllowStartOnDemand>true</AllowStartOnDemand>
    <Enabled>true</Enabled>
    <Hidden>true</Hidden>
    <ExecutionTimeLimit>PT5M</ExecutionTimeLimit>
  </Settings>
  <Actions Context="Author">
    <Exec>
      <Command>$powershell</Command>
      <Arguments>-NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$root\trace-task.ps1"</Arguments>
    </Exec>
  </Actions>
</Task>
"@
Register-ScheduledTask -TaskName 'foo_out_chromecast trace' -Xml $xml -Force | Out-Null

"Installed:"
"  heap stacks (UMDH) for $Sandbox only (from its next start)"
"  $root (administrators write; users read), $out (this user reads and deletes)"
"  task 'foo_out_chromecast trace' (SYSTEM, on demand, 5 minutes at most)"
"Undo: dev-undo.cmd as administrator."
