# SPDX-License-Identifier: GPL-3.0-or-later
#
# Makes the finished app in _build\package: a folder that runs wherever it is put, and the same as
# a ZIP file and as an installer (scripts/installer.iss). It holds the programs alone; the systems are in the user's own folder (iBolo64\instances).
# Nothing of Apple's goes in. It builds and tests the programs first; -NoBuild takes them as they are.
param([string]$Root = (Split-Path -Parent $PSScriptRoot), [switch]$NoBuild)
$ErrorActionPreference = 'Stop'
if (-not $NoBuild) {
  & (Join-Path $PSScriptRoot 'build.ps1') -Root $Root
  if ($LASTEXITCODE) { throw 'the programs do not build or do not pass their tests' }
}
$output = Join-Path $Root '_build\package'
$app = Join-Path $output 'iBolo64'
$stage = Join-Path $output 'new'
$new = Join-Path $stage 'iBolo64'
$old = Join-Path $output 'old'
foreach ($left in $stage, $old) { if (Test-Path -LiteralPath $left) { Remove-Item -Recurse -Force -LiteralPath $left } }
New-Item -ItemType Directory "$new\bin" | Out-Null

function Copy-Part([string]$From, [string]$To, [string]$Hint) {
  $path = Join-Path $Root $From
  if (-not (Test-Path -LiteralPath $path)) { throw "missing: $path (see $Hint)" }
  Copy-Item -Recurse -LiteralPath $path "$new\$To"
}
Copy-Part '_build\main\ibolo64w.exe' 'iBolo64.exe' 'scripts/build.ps1'
foreach ($name in 'density.exe', 'ikernel.exe') { Copy-Part "_build\main\$name" "bin\$name" 'scripts/build.ps1' }
foreach ($name in 'ikernel-gpu.dll', 'reims_vgpu_c.dll', 'reims-vgpu-compile.exe') { Copy-Part "_build\main\$name" "bin\$name" 'scripts/build-graphics.ps1' }
Copy-Part '_build\register\ibolo64-register.dylib' 'bin\ibolo64-register.dylib' 'scripts/build-register.ps1'
Copy-Part '_build\devagent\density-devagent' 'bin\density-devagent' 'scripts/build-devagent.ps1'
Copy-Part '_build\fwprep\fwprep.exe' 'bin\fwprep.exe' 'scripts/build-fwprep.ps1'
foreach ($name in 'ISP.mediacapture', 'idroid-installd', 'reims-graphics.bundle') { Copy-Part "_deps\$name" "bin\$name" 'README.md' }
Copy-Part '_build\licenses' 'licenses' 'scripts/collect-licenses.ps1'
New-Item -ItemType Directory "$new\docs" | Out-Null
foreach ($name in 'README.md', 'docs\README.ja.md', 'docs\README.ko.md', 'docs\README.zh-Hans.md', 'docs\README.zh-Hant.md') { Copy-Part $name $name 'README.md' }

# Nobody needs to know who built it, and where.
$real = (Get-Item -LiteralPath $Root).Target
$private = @($env:USERPROFILE, $Root) + @($real) | Where-Object { $_ } | ForEach-Object { $_; $_ -replace '\\', '/' } | Select-Object -Unique
$latin = [Text.Encoding]::GetEncoding(28591)
foreach ($file in Get-ChildItem -Recurse -File $new) {
  $text = $latin.GetString([IO.File]::ReadAllBytes($file.FullName))
  foreach ($place in $private) {
    foreach ($as in [Text.Encoding]::UTF8, [Text.Encoding]::Unicode) {
      if ($text.IndexOf($latin.GetString($as.GetBytes($place)), [StringComparison]::OrdinalIgnoreCase) -ge 0) { throw "$($file.Name) names a directory of this computer" }
    }
  }
}

$zip = "$app.zip"
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip }
& "$env:SystemRoot\System32\tar.exe" -a -c -f $zip -C $stage iBolo64
if ($LASTEXITCODE) { throw 'the ZIP file cannot be made' }

$iscc = Join-Path $Root '_deps\innosetup\ISCC.exe'
$setup = Join-Path $output 'iBolo64-setup.exe'
if (Test-Path -LiteralPath $setup) { Remove-Item -LiteralPath $setup }
if (Test-Path -LiteralPath $iscc) {
  if ([IO.File]::ReadAllText((Join-Path $Root 'CMakeLists.txt')) -notmatch 'project\(ibolo64 VERSION ([\d.]+)') { throw 'CMakeLists.txt names no version' }
  & $iscc /Qp "/DVersion=$($Matches[1])" "/DApp=$new" "/DIcon=$(Join-Path $Root 'src\ibolo64.ico')" "/DOutput=$output" (Join-Path $PSScriptRoot 'installer.iss')
  if ($LASTEXITCODE) { throw 'the installer cannot be made' }
  "made $setup"
} else { 'no installer: Inno Setup is missing (see scripts/fetch-deps.ps1)' }
# As a whole or not at all: while it runs, the folder stays as it is.
if (Test-Path -LiteralPath $app) {
  try { [IO.Directory]::Move($app, $old) } catch { throw "made $zip, but $app is in use: close it and run this again" }
}
[IO.Directory]::Move($new, $app)
foreach ($left in $stage, $old) { if (Test-Path -LiteralPath $left) { Remove-Item -Recurse -Force -LiteralPath $left } }
$size = { param($files) [Math]::Round(($files | Measure-Object Length -Sum).Sum / 1MB) }
"made $app ($(& $size (Get-ChildItem -Recurse -File $app)) MB) and $zip ($(& $size (Get-Item $zip)) MB)"