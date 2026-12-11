param([string]$ReferenceRepo, [switch]$WithDoom)
$ErrorActionPreference = 'Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
if (!$ReferenceRepo) { $ReferenceRepo=(Resolve-Path (Join-Path $repo '../PiPod-deprecated')).Path }
$out=Join-Path $repo 'build_pico_player/ui-host'
New-Item -ItemType Directory -Path $out -Force | Out-Null
$ui=Join-Path $repo 'lib/ui'
$gfx=Join-Path $repo 'lib/gfx'
$sim=Join-Path $ReferenceRepo 'sim'
$sources=@('ui_core.c','ui_shared.c','ui_anim.c','ui_widgets.c','ui_menu.c','ui_nowplaying.c','ui_brickbreaker.c','brickbreaker_logic.c') | ForEach-Object { Join-Path $ui $_ }
$sources+=@(Join-Path $ui 'assets/ui_assets_build.c')
$sources+=@(Join-Path $gfx 'gfx.c')
$sources+=@(Join-Path $gfx 'gfx_render.c')
$sources+=@(Get-ChildItem -LiteralPath (Join-Path $gfx 'fonts') -Filter '*.c' | ForEach-Object FullName)
$sources+=@(Join-Path $sim 'stub/sdk_stub.c')
$sources+=@(Join-Path $sim 'stub/ili9341_sim.c')
$sources+=@(Join-Path $PSScriptRoot 'ui_host_test.c')
$includes=@($ui,(Join-Path $ui 'assets'),$gfx,(Join-Path $gfx 'fonts'),(Join-Path $repo 'lib/display'),(Join-Path $sim 'stub'),$sim) | ForEach-Object { '-I'+$_ }
$exe=Join-Path $out 'ui_host_test.exe'
$defines=@('-DUI_ENABLE_GAMES=1','-DPIPOD_PICO_WHEEL_ONLY=1')
if ($WithDoom) { $defines += '-DUI_ENABLE_DOOM=1' }
& gcc -std=c11 -O2 -Wall -Wextra @defines @includes @sources -lm -o $exe
if ($LASTEXITCODE -ne 0) { throw 'UI host compilation failed.' }
Push-Location $out
try { & $exe; if ($LASTEXITCODE -ne 0) { throw 'UI host test failed.' } }
finally { Pop-Location }
