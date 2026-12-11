"""Capture the current PiPod UI with the existing host simulator and encode GIFs."""
import argparse
import io
from pathlib import Path
import subprocess
from PIL import Image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--reference', type=Path, required=True, help='PiPod-deprecated checkout with sim stubs and demo library')
    parser.add_argument('--cc', default='gcc')
    args = parser.parse_args()
    repo = Path(__file__).resolve().parents[1]
    reference = args.reference.resolve()
    work = repo / 'build_readme'
    output = repo / 'docs/images'
    work.mkdir(exist_ok=True)
    output.mkdir(parents=True, exist_ok=True)
    ui, gfx = repo / 'lib/ui', repo / 'lib/gfx'
    names = ['ui_core', 'ui_shared', 'ui_anim', 'ui_widgets', 'ui_menu',
             'ui_nowplaying', 'ui_brickbreaker', 'brickbreaker_logic']
    sources = [ui / f'{name}.c' for name in names]
    sources += [ui / 'assets/ui_assets_build.c', gfx / 'gfx.c', gfx / 'gfx_render.c']
    sources += sorted((gfx / 'fonts').glob('*.c'))
    sources += sorted((reference / 'lib/ui_demo_assets').glob('*.c'))
    sources += [reference / 'apps/pipod/sim_library.c', reference / 'sim/stub/sdk_stub.c',
                reference / 'sim/stub/ili9341_sim.c', repo / 'scripts/capture_readme.c']
    includes = [ui, ui / 'assets', gfx, gfx / 'fonts', repo / 'lib/display',
                reference / 'lib/ui_demo_assets', reference / 'apps/pipod',
                reference / 'sim/stub', reference / 'sim']
    executable = work / 'capture_readme.exe'
    subprocess.run([args.cc, '-std=c11', '-O2', '-Wall', '-Wextra',
                    '-DUI_ENABLE_GAMES=1', '-DUI_ENABLE_DOOM=1', '-DPIPOD_WHEEL_BOTTOM_SELECT=1',
                    *[f'-I{path}' for path in includes], *map(str, sources), '-lm', '-o', str(executable)], check=True)
    subprocess.run([str(executable)], cwd=work, check=True)
    header = b'P6\n320 240\n255\n'
    stride = len(header) + 320 * 240 * 3
    for name in ['library', 'now-playing', 'brick-breaker']:
        raw = (work / f'{name}.ppm').read_bytes()
        if len(raw) % stride:
            raise ValueError(f'Truncated frame stream for {name}')
        frames = [Image.open(io.BytesIO(raw[i:i + stride])).convert('RGB')
                  for i in range(0, len(raw), stride)]
        frames[0].save(output / f'{name}.gif', save_all=True, append_images=frames[1:],
                       duration=100, loop=0, optimize=True, disposal=2)
        frames[len(frames) // 2].save(work / f'{name}-preview.png')
        print(f'{name}: {len(frames)} frames, {(output / f"{name}.gif").stat().st_size:,} bytes')


if __name__ == '__main__':
    main()
