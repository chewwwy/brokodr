# Validate the native resource as loaded by the renamed production Electron executable.
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../../..").Path
$exe = Get-ChildItem "$root/packages/desktop/release/*/win-unpacked/Bro.Kodr.exe" | Select-Object -First 1
if (-not $exe) { throw 'Packaged Bro.Kodr.exe was not found' }
$addon = "$($exe.DirectoryName)/resources/native/brokodr.node"
if (-not (Test-Path -LiteralPath $addon)) { throw 'Missing packaged native addon' }
$env:ELECTRON_RUN_AS_NODE = '1'
$stdout = New-TemporaryFile
$stderr = New-TemporaryFile
try {
  $script = "$root/scripts/smoke-addon-electron.cjs"
  $child = Start-Process -FilePath $exe.FullName -ArgumentList "`"$script`" `"$addon`"" -Wait -PassThru -NoNewWindow -RedirectStandardOutput $stdout.FullName -RedirectStandardError $stderr.FullName
  $result = Get-Content -Raw $stdout.FullName
  if ($result) { Write-Host $result }
  Get-Content $stderr.FullName | Write-Host
  if ($child.ExitCode -ne 0 -or $result -notmatch 'native offline smoke PASS') { throw 'Packaged native smoke test failed' }
} finally {
  Remove-Item $stdout.FullName, $stderr.FullName -Force
  Remove-Item Env:ELECTRON_RUN_AS_NODE
}
