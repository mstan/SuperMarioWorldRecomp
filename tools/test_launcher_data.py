#!/usr/bin/env python3
"""Compile a ROM-free check of the arguments and data folder for launchers."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--engine', type=Path, default=ROOT / 'snesrecomp')
    parser.add_argument('--ui', type=Path, default=ROOT / 'recomp-ui')
    args = parser.parse_args()
    cxx = 'C:/msys64/mingw64/bin/g++.exe' if os.name == 'nt' else shutil.which('c++')
    if not cxx:
        raise SystemExit('A C++17 compiler is required')
    env = os.environ.copy()
    if os.name == 'nt':
        env['PATH'] = 'C:/msys64/mingw64/bin;' + env.get('PATH', '')
    with tempfile.TemporaryDirectory(prefix='smw-launcher-data-') as tmp:
        exe = Path(tmp) / ('launcher_data_test.exe' if os.name == 'nt' else 'launcher_data_test')
        subprocess.run([cxx, '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-DRECOMP_LAUNCHER=1',
                        '-I', str(ROOT / 'src'), '-I', str(args.engine.resolve() / 'runner/src'),
                        '-I', str(args.ui.resolve() / 'src'),
                        str(ROOT / 'src/smw_launcher_data.cpp'),
                        str(ROOT / 'test/launcher_data/launcher_data_test.cpp'), '-o', str(exe)],
                       cwd=ROOT, env=env, check=True)
        subprocess.run([str(exe)], cwd=tmp, env=env, check=True)


if __name__ == '__main__':
    main()
