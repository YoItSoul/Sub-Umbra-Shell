param([switch]$Uninstall)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$dest = Join-Path $env:ProgramFiles 'Umbra Shell'
$exe  = Join-Path $dest 'umbra-index.exe'
$name = 'UmbraIndex'
New-Item -ItemType Directory -Force (Join-Path $PSScriptRoot 'logs') | Out-Null
Start-Transcript (Join-Path $PSScriptRoot ("logs\install-{0}.log" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))) | Out-Null
try {
  $svc = Get-Service $name -ErrorAction SilentlyContinue
  if ($svc -and $svc.Status -ne 'Stopped') {
    Stop-Service $name -Force
    (Get-Service $name).WaitForStatus('Stopped', [TimeSpan]::FromSeconds(20))
  }
  $proc = Get-Process umbra-index -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe }
  if ($proc) { if (-not $proc.WaitForExit(10000)) { $proc | Stop-Process -Force; Start-Sleep -Milliseconds 500 } }

  if ($Uninstall) {
    if ($svc) { & sc.exe delete $name | Out-Null; Write-Host "Removed the $name service." }
    if (Test-Path $dest) { Remove-Item -Recurse -Force $dest; Write-Host "Removed $dest." }
    return
  }

  New-Item -ItemType Directory -Force $dest | Out-Null
  $built = Join-Path $root 'bin\umbra-index.exe'
  if ((Get-AuthenticodeSignature $built).Status -ne 'Valid') {
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'sign.ps1') -Files $built
  }
  Copy-Item $built $exe -Force
  Write-Host "Copied umbra-index.exe to $dest"

  if (-not $svc) {
    New-Service -Name $name -BinaryPathName "`"$exe`" --service" -DisplayName 'Umbra Index' -StartupType Automatic `
      -Description 'Keeps the list of files that Umbra Launcher searches. Uses no CPU when idle.' | Out-Null
    & sc.exe failure $name reset= 86400 actions= restart/5000/restart/5000/restart/60000 | Out-Null
    Write-Host "Created the $name service."
  }
  Start-Service $name
  Write-Host "Started $name. Waiting for the index..."
  $sw = [Diagnostics.Stopwatch]::StartNew()
  while ($sw.Elapsed.TotalSeconds -lt 60 -and -not (Test-Path '\\.\pipe\umbra-index')) { Start-Sleep -Milliseconds 250 }
  if (Test-Path '\\.\pipe\umbra-index') { Write-Host ("Index ready after {0:N1} s." -f $sw.Elapsed.TotalSeconds) }
  else { Write-Host 'The index did not start answering within 60 s.' -ForegroundColor Yellow }
} catch {
  Write-Host "FAILED: $($_.Exception.Message)" -ForegroundColor Red
} finally {
  Stop-Transcript | Out-Null
}
