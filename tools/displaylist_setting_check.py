#!/usr/bin/env python3
"""Check every setting row in menu_displaylist.c has a descriptor.

A { MENU_ENUM_LABEL_X, PARSE_ONLY_*, ... } row shows the setting whose
descriptor menu_setting.c registers for X. With no descriptor,
menu_setting_find_enum() returns NULL and the row is dropped without a
word: the option exists in the config file only, and the Qt settings
page loses it the same way. A descriptor is registered either in
menu/menu_setting.c or by a row of settings/settings_def_*.h, so any
mention of X in those files counts.

BASELINE holds the rows that had no descriptor when this check was
added. Remove a name once its row is fixed or deleted; never add one.

Usage:
  tools/displaylist_setting_check.py [--root DIR]
  tools/displaylist_setting_check.py --selftest
"""

import argparse
import glob
import os
import re
import sys

ROW     = re.compile(r'\{\s*MENU_ENUM_LABEL_([A-Z0-9_]+)\s*,\s*PARSE_ONLY_[A-Z_]+')
WORD    = re.compile(r'\b(?:MENU_ENUM_LABEL_)?([A-Z][A-Z0-9_]+)\b')
COMMENT = re.compile(r'/\*.*?\*/', re.S)

BASELINE = {
    'CHEEVOS_LEADERBOARDS_ENABLE',
    'INPUT_DESCRIPTOR_HIDE_UNBOUND',
    'INPUT_DESCRIPTOR_LABEL_SHOW',
    'VIDEO_FORCE_RESOLUTION',
}


def read(path):
    with open(path, encoding='utf-8', errors='replace') as f:
        return COMMENT.sub('', f.read())


def missing(displaylist, sources):
    rows  = set(ROW.findall(displaylist))
    known = set()
    for text in sources:
        known |= set(WORD.findall(text))
    return sorted(rows - known)


def check(root):
    dl   = read(os.path.join(root, 'menu', 'menu_displaylist.c'))
    srcs = [read(os.path.join(root, 'menu', 'menu_setting.c'))]
    srcs += [read(p) for p in
             sorted(glob.glob(os.path.join(root, 'settings', 'settings_def_*.h')))]
    miss = missing(dl, srcs)
    bad  = [m for m in miss if m not in BASELINE]
    gone = sorted(BASELINE - set(miss))
    for m in bad:
        print('menu_displaylist.c: MENU_ENUM_LABEL_%s has no descriptor in '
              'menu/menu_setting.c or settings/settings_def_*.h, so its '
              'menu entry never shows' % m)
    for m in gone:
        print('BASELINE names %s, which now has a descriptor or no row: '
              'remove it from the list' % m)
    return 1 if bad or gone else 0


def selftest():
    dl   = ('{MENU_ENUM_LABEL_A_B, PARSE_ONLY_BOOL, false},\n'
            '{MENU_ENUM_LABEL_C, PARSE_ONLY_UINT, true},\n'
            '/* {MENU_ENUM_LABEL_D, PARSE_ONLY_BOOL, false}, */\n')
    srcs = ['S_BOOL(a_b, A_B, "a_b", 0)', 'x /* C */']
    got  = missing(COMMENT.sub('', dl), [COMMENT.sub('', s) for s in srcs])
    if got != ['C']:
        print('selftest: wanted [\'C\'], got %s' % got)
        return 1
    print('selftest passed')
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default=os.path.join(
        os.path.dirname(os.path.abspath(__file__)), '..'))
    ap.add_argument('--selftest', action='store_true')
    a = ap.parse_args()
    return selftest() if a.selftest else check(a.root)


if __name__ == '__main__':
    sys.exit(main())
