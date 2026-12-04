# As administrator: takes away everything dev-setup.ps1 installed - the task, the heap stack
# collection for the sandbox, and C:\ProgramData\foo_out_chromecast-dev with any traces in it.
#Requires -RunAsAdministrator
$ErrorActionPreference = 'Continue'
Unregister-ScheduledTask -TaskName 'foo_out_chromecast trace' -Confirm:$false -ErrorAction SilentlyContinue
& cmd.exe /c "`"$PSScriptRoot\umdh-disable.cmd`""
$base = 'C:\ProgramData\foo_out_chromecast-dev'
if (Test-Path -LiteralPath $base) {
  if ((Get-Item -LiteralPath $base -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
    "Not removed: $base is a link or junction"
  } else {
    Remove-Item -LiteralPath $base -Recurse -Force
  }
}
"Removed: the task, heap stacks for the sandbox, $base."
