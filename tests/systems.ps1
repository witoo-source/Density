# SPDX-License-Identifier: GPL-3.0-or-later
#
# The commands for the systems of a computer, in a home made up for them.
param([Parameter(Mandatory)][string]$Build)
$ErrorActionPreference = 'Stop'
$base = Join-Path $Build 'systems-test'
if (Test-Path $base) { Remove-Item -Recurse -Force $base }
$program = "$base\_build\test\density.exe"
$env:IBOLO64_HOME = "$base\home"
$instances = "$base\home\instances"
New-Item -ItemType Directory (Split-Path $program), "$instances\something else" | Out-Null
Copy-Item "$Build\density.exe" $program
$script:bad = 0
function Test-Command([string]$Name, [int]$Code, [string]$Pattern, [string[]]$Words) {
  $script:ErrorActionPreference = 'Continue'
  $text = (& $program @Words 2>&1 | ForEach-Object { "$_" }) -join "`n"
  $script:ErrorActionPreference = 'Stop'
  if ($LASTEXITCODE -ne $Code -or $text -notmatch $Pattern) { ++$script:bad; "FAILED ${Name}: code $LASTEXITCODE, $text" } else { "ok $Name" }
}
function New-System([string]$Path, [string]$Version, [switch]$Cut) {
  $core = "$instances\$Path\root\System\Library\CoreServices"
  New-Item -ItemType Directory $core, "$instances\$Path\disks" | Out-Null
  Set-Content "$core\SystemVersion.plist" "<dict><key>ProductBuildVersion</key><string>1A1</string><key>ProductVersion</key> <string>$Version</string></dict>"
  Set-Content "$instances\$Path\root\.system-volume" ''
  Set-Content "$instances\$Path\disks\disk0s1" ''
  if ($Cut) { Set-Content "$instances\$Path\importing" '1' }
}
Test-Command 'none' 1 'no system yet' @('systems')
Test-Command 'none to start' 1 'no system yet' @('start')
New-System 'ios' '27.2.1'
New-System 'Second one' '28.0'
New-System 'Third' '28.0' -Cut
Test-Command 'list' 0 '^\* ios\t27\.2\.1 \(1A1\)\toff\t.*\n  Second one\t28\.0 .*\n  Third\t.*\tincomplete\t[^\n]*$' @('systems')
Test-Command 'use' 0 '^$' @('use', 'second ONE')
Test-Command 'list again' 0 '(?m)^\* Second one' @('systems')
Test-Command 'use another' 1 'no such system' @('use', 'Fourth')
Test-Command 'use a part' 1 'not complete' @('use', 'Third')
Test-Command 'status of a part' 1 'not complete' @('--system', 'Third', 'status')
Test-Command 'status of none' 1 'no such system' @('--system', 'Fourth', 'status')
Test-Command 'memory of the phone' 0 '^6 GB$' @('memory')
Test-Command 'memory set' 0 '^$' @('memory', '8')
Test-Command 'memory kept' 0 '^8 GB$' @('memory')
Test-Command 'memory of the other' 0 '^6 GB$' @('--system', 'ios', 'memory')
foreach ($wrong in '3', '17', '6.5', 'much') { Test-Command "memory $wrong" 2 'whole number' @('memory', $wrong) }
Test-Command 'refresh of the phone' 0 '^60 Hz$' @('refresh')
Test-Command 'refresh set' 0 '^$' @('refresh', '120')
Test-Command 'refresh kept' 0 '^120 Hz$' @('refresh')
Test-Command 'refresh of the other' 0 '^60 Hz$' @('--system', 'ios', 'refresh')
foreach ($wrong in '75', '0', '-60', '90.5', 'fast') { Test-Command "refresh $wrong" 2 '60, 90 or 120' @('refresh', $wrong) }
Test-Command 'serial of the phone' 0 '^F2LXJ0NN0D27$' @('serial')
Test-Command 'serial set' 0 '^Abc123$' @('serial', 'Abc123')
Test-Command 'serial random' 0 '^[C-P][0-9A-Z]{11}$' @('serial', 'random')
Test-Command 'serial wrong' 2 'letters and digits' @('serial', 'a-b')
Test-Command 'serial default' 0 '^F2LXJ0NN0D27$' @('serial', 'default')
Test-Command 'language unknown' 0 '^not known\n' @('language')
Test-Command 'language wrong' 2 'no such language' @('language', 'xx')
Test-Command 'language set' 0 '^$' @('language', 'zh-Hans')
Test-Command 'language waits' 0 '^zh-Hans \(from the next start on\)\n' @('language')
Test-Command 'language of the other' 0 '^not known\n' @('--system', 'ios', 'language')
$aside = "$instances\Second one\root\private\var\dirs_cleaner"
New-Item -ItemType Directory "$aside\Ab\tmp", "$instances\Second one\root\private\var\tmp" | Out-Null
[IO.File]::WriteAllBytes("$aside\Ab\tmp\old", (New-Object byte[] 3MB))
Set-ItemProperty "$aside\Ab\tmp\old" IsReadOnly $true
Set-Content "$instances\Second one\root\private\var\tmp\now" 'x'
Test-Command 'clean' 0 '^3 MB$' @('clean')
Test-Command 'clean again' 0 '^0 MB$' @('clean')
if (@(Get-ChildItem $aside).Count -or -not (Test-Path "$instances\Second one\root\private\var\tmp\now")) { ++$bad; 'FAILED clean took too little or too much' }
Test-Command 'import nothing' 1 'no such file' @('import', "$base\none.ipsw")
Set-Content "$base\x.ipsw" 'x'
Test-Command 'import without the tool' 1 'missing: .*fwprep\.exe' @('import', "$base\x.ipsw")
New-Item -ItemType Directory "$base\_build\fwprep" | Out-Null
foreach ($empty in "$base\_build\fwprep\fwprep.exe", "$base\_build\test\ikernel.exe") { Set-Content $empty '' }
Test-Command 'import to a taken name' 1 'of this name' @('import', "$base\x.ipsw", 'IOS')
Test-Command 'import to no name' 1 'not a name' @('import', "$base\x.ipsw", '..\x')
if (@(Get-ChildItem $instances).Count -ne 4) { ++$bad; 'FAILED something is left' }
# Another folder: the systems stay, or go along.
$other = "$base\Other place"
Test-Command 'folder' 0 '\\home\\instances$' @('folder')
Test-Command 'folder with a part' 1 'Third is not complete' @('folder', $other, 'move')
Remove-Item -Recurse "$instances\Third"
Test-Command 'another folder' 0 '\\Other place$' @('folder', $other)
Test-Command 'nothing there' 1 'no system yet' @('systems')
Test-Command 'the usual folder' 0 '\\home\\instances$' @('folder', 'default')
Test-Command 'still there' 0 'Second one' @('systems')
Test-Command 'move' 0 '\\Other place$' @('folder', $other, 'move')
Test-Command 'moved' 0 'Other place\\ios\n.*Other place\\Second one' @('systems')
if (Test-Path "$instances\ios") { ++$bad; 'FAILED left behind' }
New-System 'ios' '27.2.1'
Test-Command 'move onto another' 1 'of this name' @('folder', 'default', 'move')
Test-Command 'nothing changed' 0 'Other place\\ios\n.*Other place\\Second one' @('systems')
exit [int]($bad -gt 0)
