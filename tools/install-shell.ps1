param([switch]$Uninstall)
$ErrorActionPreference = 'Stop'
$dest = Join-Path $env:LOCALAPPDATA 'Programs\Umbra Shell'
$exe  = Join-Path $dest 'umbra-shell.exe'
$run  = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$task = 'Umbra Shell'
$user = "$env:USERDOMAIN\$env:USERNAME"

foreach ($p in Get-Process umbra-shell -ErrorAction SilentlyContinue) {
  & $p.Path --quit
  if (-not $p.WaitForExit(5000)) { $p | Stop-Process -Force }
}

if ($Uninstall) {
  if (Test-Path $exe) { Start-Process $exe -ArgumentList '--restore-taskbar' -Wait }
  Remove-ItemProperty -Path $run -Name $task -ErrorAction SilentlyContinue
  Unregister-ScheduledTask -TaskName $task -Confirm:$false -ErrorAction SilentlyContinue
  if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
  Write-Host "Umbra Shell removed. The Win key opens Start again and Explorer's taskbar is back."
  return
}

New-Item -ItemType Directory -Force $dest | Out-Null
$built = Join-Path (Split-Path $PSScriptRoot) 'bin\umbra-shell.exe'
if ((Get-AuthenticodeSignature $built).Status -ne 'Valid') {
  & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'sign.ps1') -Files $built
}
Copy-Item $built $exe -Force

$how = 'a logon task'
try {
  $action    = New-ScheduledTaskAction -Execute $exe
  $trigger   = New-ScheduledTaskTrigger -AtLogOn -User $user
  $principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
  $settings  = New-ScheduledTaskSettingsSet -Priority 4 -ExecutionTimeLimit ([TimeSpan]::Zero) -AllowStartIfOnBatteries `
                 -DontStopIfGoingOnBatteries -MultipleInstances IgnoreNew
  Register-ScheduledTask -TaskName $task -Action $action -Trigger $trigger -Principal $principal -Settings $settings `
    -Description 'Starts the Umbra launcher and bar at logon.' -Force | Out-Null
  Remove-ItemProperty -Path $run -Name $task -ErrorAction SilentlyContinue
} catch {
  $how = "the Run key (the logon task needs an elevated PowerShell once: $($_.Exception.Message.Trim()))"
  New-ItemProperty -Path $run -Name $task -Value "`"$exe`"" -PropertyType String -Force | Out-Null
}
Start-Process $exe
Write-Host "Umbra Shell installed to $dest and set to start with Windows through $how."
