# Run from the repository root after bun install. Uses the installed Electron's
# headers/import library and node-gyp's Windows delay-load hook for the renamed EXE.
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../../..").Path
$electron = node -p "require(require.resolve('electron/package.json', {paths: ['./packages/desktop']})).version"
if ($LASTEXITCODE -ne 0 -or $electron -notmatch '^30\.\d+\.\d+$') { throw 'Could not detect installed Electron 30 from the repository root' }
$dest = "$root/packages/native/build/electron-addon"
Push-Location $PSScriptRoot
try {
  # 12.1.0 recognizes Visual Studio 2026 as well as VS 2022.
  & npx.cmd --yes --package=node-gyp@12.1.0 node-gyp rebuild --arch=x64 "--target=$electron" --dist-url=https://electronjs.org/headers
  if ($LASTEXITCODE -ne 0) { throw 'Electron addon build failed' }
  New-Item -ItemType Directory -Path $dest -Force | Out-Null
  Copy-Item build/Release/brokodr.node "$dest/brokodr.node" -Force
} finally { Pop-Location }
