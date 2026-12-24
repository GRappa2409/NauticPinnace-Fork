#!/usr/bin/env python3
"""Collect one board's images for the browser flasher (GitHub Actions).

    python tools/ci_flasher.py --board 5b --out out/5b

The workflow .github/workflows/flasher.yml builds each board on a machine of
its own and calls this afterwards. It is the small brother of
gen_web_flasher.py, which builds all three boards on the maintainer's PC and
rewrites docs/flash/ in the repository; this one only copies what PlatformIO
has just built. Flash offsets, board list and manifest layout come from there.
"""
import argparse
import json
import os
import shutil
import sys

import gen_web_flasher as g
import psram_budget


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--board', required=True, choices=[b['key'] for b in g.BOARDS])
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    board = next(b for b in g.BOARDS if b['key'] == a.board)
    build = os.path.join(g.PIO_CORE, 'build', 'nauticpinnace', board['env'])
    os.makedirs(a.out, exist_ok=True)
    for _, fn in g.PARTS:
        src = (g.find_boot_app0([os.path.join(g.PIO_CORE, 'packages')])
               if fn == 'boot_app0.bin' else os.path.join(build, fn))
        if not os.path.isfile(src):
            sys.exit('missing: %s' % src)
        shutil.copy(src, os.path.join(a.out, fn))
    manifest = {
        'name': 'NauticPinnace %s (Signal K)' % board['label'].split('(')[0].strip(),
        'version': g.fw_version(),
        'new_install_prompt_erase': True,
        'new_install_improv_wait_time': 0,
        'np_setup': 1,
        'builds': [{
            'chipFamily': 'ESP32-S3',
            'parts': [{'path': fn, 'offset': int(off, 16)} for off, fn in g.PARTS],
        }],
    }
    with open(os.path.join(a.out, 'manifest.json'), 'w') as fh:
        json.dump(manifest, fh, indent=1)
    # 7B and 5B: a build that leaves too little PSRAM costs screens their
    # drawing area. Worth a warning on the run's page, not a missing flasher.
    if a.board != '4':
        for p in psram_budget.problems(os.path.join(build, 'firmware.elf'), a.board):
            print('::warning title=PSRAM %s::%s' % (a.board, p))
    print('%s: %s' % (a.out, ', '.join(sorted(os.listdir(a.out)))))


if __name__ == '__main__':
    main()
