#!/usr/bin/env python3
"""Put this board's name in the loader's HakiOS banner, not the reference board's.

Upstream's console_banner() (arch/arm64/boot/src/console.c) hard-codes its own
bring-up phone in the last line:

    print("  Open XNU boot environment  /  POCO X5 Pro\\n\\n");

On hotdogb the board is OnePlus 7T (description in board.dts).  The loader is built
straight from the checked-out tree, so the edit is made there before the build.

usage: banner.py CONSOLE_C BOARD_DTS
"""
import re
import sys


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    console, dts = sys.argv[1], sys.argv[2]
    m = re.search(r'^\s*description\s*=\s*"([^"]+)"', open(dts, encoding='utf-8').read(), re.M)
    if not m:
        sys.exit(f'{dts}: no description')
    name = m.group(1)
    text = open(console, encoding='utf-8', newline='').read()
    old = 'Open XNU boot environment  /  POCO X5 Pro'
    new = f'Open XNU boot environment  /  {name}'
    if new in text:
        print(f'{console}: banner already says {name}')
        return
    if text.count(old) != 1:
        sys.exit(f'{console}: the banner line is not there once ({text.count(old)})')
    open(console, 'w', encoding='utf-8', newline='').write(text.replace(old, new))
    print(f'{console}: banner now says {name}')


main()
