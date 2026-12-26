#!/usr/bin/env python3
"""Title screen: the backdrop stays visible in the file menu (GitHub #49).

One hidden run presses Start while the title circle still grows, after it is
open, and again after console resets. Each time the colour window must be left
fully open, OBJSEL must hold the boot value and the menu must show the level.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
PRESSES = (2, 25, 55, 73, 74, 75, 76, 100, 300)  # frames after the circle starts


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--build', type=Path, required=True)
    ap.add_argument('--rom', type=Path, default=ROOT / 'smw.sfc')
    args = ap.parse_args()
    build = args.build.resolve()
    root = Path(tempfile.mkdtemp(prefix='smw-title-', dir=build))
    (root / 'saves').mkdir()
    shutil.copytree(ROOT / 'mods/preloaded/packages', root / 'mods/preloaded/packages')
    script = []
    for n, wait in enumerate((25,) + PRESSES):  # the first press follows a cold boot
        script += (['reset'] if n else []) + ['until 100 == 06', f'wait {wait}', 'press start 3',
                                             'wait 40', f'dump menu{n}']
    (root / 'title.script').write_text('\n'.join(script + ['quit']) + '\n')
    (root / 'config.ini').write_text('[General]\nAutosave=0\nDisableFrameDelay=1\nSkipLauncher=1\n'
        '[Graphics]\nWindowSize=512x448\nOutputMethod=SDL-Software\n[Sound]\nEnableAudio=0\n')
    env = {k: v for k, v in os.environ.items() if not k.startswith(('SMW_', 'SNESRECOMP_', 'LNG_'))}
    env.update(SNESRECOMP_WINDOW_HIDDEN='1', LNG_TEST_HIDDEN='1', SNESRECOMP_NO_DIALOGS='1',
               SNESRECOMP_NO_LAUNCHER='1', SDL_AUDIODRIVER='dummy', SDL_AUDIO_DRIVER='dummy',
               SNESRECOMP_DUMP_DIR=str(root))
    if Path('C:/msys64/mingw64/bin').is_dir():
        env['PATH'] = 'C:/msys64/mingw64/bin;' + env['PATH']
    exe = build / ('SuperMarioWorldSNESRecomp.exe' if os.name == 'nt' else 'SuperMarioWorldSNESRecomp')
    with (root / 'log.txt').open('w') as log:
        subprocess.run([str(exe), str(args.rom.resolve(strict=True)), '--config', str(root / 'config.ini'),
                        '--script', str(root / 'title.script')], cwd=root, env=env, stdout=log,
                       stderr=subprocess.STDOUT, check=True)
    failures = []
    for n in range(len(PRESSES) + 1):
        regs = json.loads((root / f'menu{n}.regs.json').read_text())
        picture = (root / f'menu{n}.fb.bgrx').read_bytes()
        # Upper left of the framed picture: sky, never logo, menu text or border.
        sky = {picture[(y * 256 + x) * 4:(y * 256 + x) * 4 + 3] for y in range(24, 32) for x in range(80, 200)}
        if regs['window'][:2] != [0, 255] or regs['obsel'] != 3 or b'\0\0\0' in sky:
            failures.append((n, regs['window'][:2], regs['obsel']))
    assert not failures, f'black title menu: (press, window, OBJSEL) {failures}'
    print(f'title menu backdrop visible after {len(PRESSES) + 1} presses, {len(PRESSES)} resets: passed')
    shutil.rmtree(root)


if __name__ == '__main__':
    main()
