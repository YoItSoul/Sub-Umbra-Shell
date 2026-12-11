param([string[]]$Files)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
if (-not $Files) { $Files = @("$root\bin\umbra-shell.exe", "$root\bin\umbra-index.exe") }

foreach ($name in 'KAIJU_SIGN_AZURE_DLIB', 'KAIJU_SIGN_AZURE_METADATA', 'KAIJU_SIGNTOOL') {
  $value = [Environment]::GetEnvironmentVariable($name, 'User')
  if ($value -and -not (Get-Item "env:$name" -ErrorAction SilentlyContinue)) { Set-Item "env:$name" $value }
}
if (-not ($env:KAIJU_SIGN_AZURE_DLIB -and $env:KAIJU_SIGN_AZURE_METADATA)) {
  Write-Host 'Not signed: KAIJU_SIGN_AZURE_DLIB and KAIJU_SIGN_AZURE_METADATA are not set.'
  exit 0
}

$signtool = $env:KAIJU_SIGNTOOL
if (-not ($signtool -and (Test-Path $signtool))) {
  $signtool = Get-ChildItem 'C:\Program Files (x86)\Windows Kits\10\bin' -Recurse -Filter signtool.exe -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -match '\\x64\\' } | Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
}
if (-not $signtool) { Write-Host 'Not signed: signtool.exe was not found (install the Windows SDK or set KAIJU_SIGNTOOL).'; exit 1 }

foreach ($f in $Files) {
  & $signtool sign /q /fd SHA256 /tr http://timestamp.acs.microsoft.com /td SHA256 /d 'Umbra Shell' /dlib $env:KAIJU_SIGN_AZURE_DLIB /dmdf $env:KAIJU_SIGN_AZURE_METADATA $f
  if ($LASTEXITCODE) { Write-Host "Signing failed for $f (sign in with az login first)."; exit 1 }
  & $signtool verify /pa /q $f | Out-Null
  if ($LASTEXITCODE) { Write-Host "The signature on $f does not verify."; exit 1 }
  $who = (Get-AuthenticodeSignature $f).SignerCertificate.Subject -replace ',.*', ''
  Write-Host "Signed $(Split-Path $f -Leaf) ($who)"
}
