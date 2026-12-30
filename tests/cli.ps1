# SPDX-License-Identifier: GPL-3.0-or-later
#
# The command line against a session that runs a waiting guest program and draws nothing.
param([Parameter(Mandatory)][string]$Build)
$ErrorActionPreference = 'Stop'
$base = Join-Path $Build 'cli-test'
if (Test-Path $base) { Remove-Item -Recurse -Force $base }
$root = Join-Path $base 'root'
New-Item -ItemType Directory (Join-Path $root 'dev') | Out-Null
$script:bad = 0
function Test-Command([string]$Name, [int]$Code, [string]$Pattern, [string[]]$Words) {
  $script:ErrorActionPreference = 'Continue'
  $text = (& "$Build\density.exe" --root $root @Words 2>&1 | ForEach-Object { "$_" }) -join "`n"
  $script:ErrorActionPreference = 'Stop'
  if ($LASTEXITCODE -ne $Code -or $text -notmatch $Pattern) { ++$script:bad; "FAILED ${Name}: code $LASTEXITCODE, $text" } else { "ok $Name" }
}
Test-Command 'help' 0 'usage:' @('help')
Test-Command 'not running' 1 'not running' @('status')
$session = Start-Process "$Build\ikernel.exe" "--no-window --root `"$root`" `"$Build\guest\waits`"" -WindowStyle Hidden -PassThru
try {
  $ErrorActionPreference = 'Continue'
  for ($i = 0; $i -lt 50; ++$i) {
    & "$Build\density.exe" --root $root status 2>&1 | Out-Null
    if (-not $LASTEXITCODE) { break }
    Start-Sleep -Milliseconds 100
  }
  $ErrorActionPreference = 'Stop'
  Test-Command 'status' 0 "process $($session.Id)\nguests 1\nscreen on" @('status')
  Test-Command 'ps' 0 '\d+\t\d+\t.*waits' @('ps')
  Test-Command 'same root, other spelling' 0 'guests 1' @('--root', "$($root.ToUpper())\", 'status')
  Test-Command 'actions' 0 '^process' @('tap', '0.5', '0.5', 'swipe', '0.5', '0.9', '0.5', '0.2', '0.1', 'key', 'cmd+v', 'key', 'volup',
    'type', 'Ab 1~?', 'home', 'wake', 'sleep', '0.1', 'status')
  Test-Command 'off the screen' 2 '0 to 1' @('tap', '5', '0.5')
  Test-Command 'too few numbers' 2 'needs 4 numbers' @('swipe', '0.1', '0.2', '0.3')
  Test-Command 'unknown key' 2 'no such key' @('key', 'cmd+nothing')
  Test-Command 'unknown letter' 2 'not on the keyboard' @('type', [string][char]0x4E2D)
  Test-Command 'unknown command' 2 'no such command' @('status', 'dance')
  Test-Command 'no picture' 1 'no picture yet' @('shot', "$base\shot.png")
  Set-Content "$base\A b.ipa" 'x'
  Test-Command 'not an app' 1 'install-app|missing' @('install', "$base\A b.ipa")
  Test-Command 'stop' 0 '' @('stop')
  if (-not $session.WaitForExit(5000)) { ++$bad; 'FAILED the session goes on' }
} finally { if (-not $session.HasExited) { $session.Kill() } }
Test-Command 'no camera at first' 0 '^off$' @('camera')
Test-Command 'camera what' 2 'on, off or test' @('camera', 'dance')
Test-Command 'microphone at first' 0 '^off$' @('microphone')
Test-Command 'microphone on' 0 '' @('microphone', 'on')
Test-Command 'microphone is on' 0 '^on$' @('microphone')
Test-Command 'microphone off' 0 '' @('microphone', 'off')
Test-Command 'microphone is off' 0 '^off$' @('microphone')
Test-Command 'sound at first' 0 '^on$' @('sound')
Test-Command 'sound what' 2 'on or off' @('sound', 'dance')
Test-Command 'sound off' 0 '' @('sound', 'off')
Test-Command 'sound is off' 0 '^off$' @('sound')
Test-Command 'sound on' 0 '' @('sound', 'on')
Test-Command 'sound is on' 0 '^on$' @('sound')
# The order of translations, out of recordings.
function Write-Blocks([string]$File, [uint64[]]$Values) { [IO.File]::WriteAllBytes("$base\record\$File", [byte[]]($Values | ForEach-Object { [BitConverter]::GetBytes($_) })) }
New-Item -ItemType Directory "$base\record", "$base\empty" | Out-Null
Write-Blocks '12.blocks' 7, 0x180000010, 0x100000000, 0x180000020, 0, 0x180000030
Write-Blocks '34.blocks' 7, 0x180000020, 0x180000040
Test-Command 'order' 0 '^3 blocks' @('order', "$base\record", '34')
$order = [IO.File]::ReadAllBytes("$base\translations.first")
$order = for ($i = 0; $i -lt $order.Length; $i += 8) { [BitConverter]::ToUInt64($order, $i) }
if (($order -join ' ') -ne (7, 0x180000020, 0x180000040, 0x180000010 -join ' ')) { ++$bad; "FAILED the order: $order" }
Write-Blocks '56.blocks' 8, 0x180000010
Test-Command 'order of two systems' 1 'different systems' @('order', "$base\record")
Test-Command 'order of nothing' 1 'nothing was recorded' @('order', "$base\empty")
# The shared folder needs no session.
Test-Command 'nothing to share' 1 'open the app Files' @('share')
$group = Join-Path $root 'private\var\mobile\Containers\Shared\AppGroup\5D6D3A3E'
$place = Join-Path $group 'File Provider Storage\Windows'
New-Item -ItemType Directory (Split-Path $place), "$base\pc\inner", "$base\out" | Out-Null
Set-Content (Join-Path $group '.com.apple.mobile_container_manager.metadata.plist') 'x group.com.apple.FileProvider.LocalStorage x'
$chinese = -join [char[]](0x6587, 0x4EF6)
Set-Content "$base\pc\$chinese a.txt" 'one'
Set-Content "$base\pc\inner\b.txt" 'two'
Test-Command 'share' 0 'cli-test\\shared' @('share')
Test-Command 'put a file' 0 'a\.txt' @('share', 'put', "$base\pc\$chinese a.txt")
Test-Command 'put a folder' 0 '^inner' @('share', 'put', "$base\pc\inner\")
Test-Command 'put again' 1 'there already' @('share', 'put', "$base\pc\inner")
Test-Command 'ls' 0 '^-\tinner/\n\d+\t.* a\.txt$' @('share', 'ls')
Test-Command 'ls a folder' 0 '^\d+\tb\.txt$' @('share', 'ls', 'inner')
Test-Command 'ls outside' 1 'not in the shared' @('share', 'ls', 'inner/../..')
if ((Get-Content "$base\shared\inner\b.txt") -ne 'two') { ++$bad; 'FAILED the link does not lead to the folder' }
Set-Content -LiteralPath "$place\a$([char]0xF03A)b.txt" 'four'
Test-Command 'get a name Windows does not allow' 0 'a_b\.txt' @('share', 'get', 'a:b.txt', "$base\out")
Test-Command 'get a folder' 0 'copy' @('share', 'get', 'inner', "$base\copy")
if ((Get-Content "$base\copy\b.txt") -ne 'two' -or (Get-Content "$base\out\a_b.txt") -ne 'four') { ++$bad; 'FAILED get' }
Test-Command 'link' 0 'desk' @('share', 'link', "$base\desk")
if (@(Get-ChildItem "$base\desk").Count -ne 3) { ++$bad; 'FAILED link' }
# iOS hears of what Windows puts there.
$watcher = Start-Process "$Build\ikernel.exe" "--no-window --root `"$root`" `"$Build\guest\shared_events`"" -WindowStyle Hidden -PassThru
$null = $watcher.Handle  # keeps the exit code
for ($i = 0; $i -lt 50 -and -not $watcher.WaitForExit(100); ++$i) { New-Item -ItemType File "$base\shared\new $i" | Out-Null }
if (-not $watcher.HasExited) { $watcher.Kill(); ++$bad; 'FAILED no event of a new file' }
elseif ($watcher.ExitCode) { ++$bad; "FAILED the event: check $($watcher.ExitCode)" }
Test-Command 'share what' 1 'share: ls' @('share', 'dance')
Test-Command 'stopped' 1 'not running' @('stop')
exit [int]($bad -gt 0)
