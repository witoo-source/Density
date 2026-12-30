# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds Density's guest devagent (src/guest/devagent.m) into _build/devagent/density-devagent
# using llvm-mingw and synthetic TBD stubs (no macOS / Xcode SDK required).
param([string]$Clang)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not $Clang) { $Clang = "$root\_deps\llvm-mingw\*\bin" }
$bin = (Resolve-Path $Clang).Path
$work = "$root\_build\devagent"
New-Item -ItemType Directory -Force $work | Out-Null

function Write-Stub([string]$Name, [string]$Install, [string]$Symbols, [string]$Classes) {
  $classList = if ($Classes) { "`n    objc-classes: [ $Classes ]" }
  $symbolList = if ($Symbols) { "`n    symbols: [ $Symbols ]" }
  [IO.File]::WriteAllText("$work\$Name.tbd", @"
--- !tapi-tbd
tbd-version: 4
targets: [ arm64-ios ]
install-name: '$Install'
exports:
  - targets: [ arm64-ios ]$symbolList$classList
...
"@.Replace("`r`n", "`n"))
}

$frameworks = '/System/Library/Frameworks'
$private = '/System/Library/PrivateFrameworks'
Write-Stub System /usr/lib/libSystem.B.dylib 'dyld_stub_binder, ___stack_chk_fail, ___stack_chk_guard, _dispatch_semaphore_create, _dispatch_semaphore_signal, _dispatch_semaphore_wait, _dispatch_time, _usleep, _strcmp, _strchr, __Unwind_Resume, __NSConcreteStackBlock, __Block_object_assign, __Block_object_dispose'
Write-Stub objc /usr/lib/libobjc.A.dylib '_objc_msgSend, _objc_getClass, _objc_opt_new, _objc_retain, _objc_release, _objc_storeStrong, _objc_retainAutoreleasedReturnValue, _objc_autoreleaseReturnValue, _objc_claimAutoreleasedReturnValue, _objc_unsafeClaimAutoreleasedReturnValue, _objc_autoreleasePoolPush, _objc_autoreleasePoolPop, ___objc_personality_v0' 'NSObject'
Write-Stub CoreFoundation "$frameworks/CoreFoundation.framework/CoreFoundation" '___CFConstantStringClassReference' 'NSArray, NSMutableArray, NSDictionary, NSMutableDictionary, NSURL'
Write-Stub Foundation "$frameworks/Foundation.framework/Foundation" '_NSLog' 'NSString, NSNumber, NSFileManager, NSError'
Write-Stub CoreServices "$frameworks/CoreServices.framework/CoreServices" '' 'LSApplicationWorkspace, LSApplicationProxy'
Write-Stub FrontBoardServices "$private/FrontBoardServices.framework/FrontBoardServices" '' 'FBSOpenApplicationService, FBSOpenApplicationOptions, FBSSystemService'

& "$bin\clang.exe" -no-canonical-prefixes '--target=arm64-apple-ios16.0' '-fobjc-runtime=ios-16.0' -fobjc-arc -O1 -Wall -Wno-objc-root-class -Wno-incompatible-pointer-types -c "$root\src\guest\devagent.m" -o "$work\devagent.o"
if ($LASTEXITCODE -ne 0) { throw 'clang failed' }

$stubs = 'System', 'objc', 'CoreFoundation', 'Foundation', 'CoreServices', 'FrontBoardServices' | ForEach-Object { "$work\$_.tbd" }
$out = "$work\density-devagent"
& "$bin\ld.lld.exe" -flavor darwin -arch arm64 -platform_version ios '16.0' '16.0' -headerpad 0x400 -o $out "$work\devagent.o" $stubs
if ($LASTEXITCODE -ne 0) { throw 'the linker failed' }
Write-Host "built $out"
