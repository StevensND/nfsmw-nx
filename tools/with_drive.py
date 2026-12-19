#!/usr/bin/env python3
r"""Port 753 (pgr4-nx and the base, 2026-12-12): a command run with a drive letter that means a folder. A PGO profile fits
only a build of the same sources at the same paths (docs/building.md, section 4), so a second PC that keeps them under C:
builds them under the first one's D: this way. `subst` does the same unless the letter is in use (a USB drive); this also
works then. Nothing on that drive is touched, but its letter means the folder until the command ends: for the whole PC
when this runs as an administrator over SSH, so do not use the drive meanwhile. Two at once are fine: each takes away its
own. A killed run leaves the letter behind; --remove takes it away (or a restart does).

    python tools/with_drive.py D: C:\ cmd /c build.bat
    python tools/with_drive.py --remove D: C:\
"""
import ctypes
import os
import re
import subprocess
import sys

RAW, REMOVE, EXACT = 1, 2, 4  # DDD_RAW_TARGET_PATH, DDD_REMOVE_DEFINITION, DDD_EXACT_MATCH_ON_REMOVE


def main():
    remove = '--remove' in sys.argv[1:2]
    if remove:
        del sys.argv[1]
    if len(sys.argv) < (3 if remove else 4) or not re.fullmatch(r'[A-Za-z]:', sys.argv[1]):
        sys.exit(__doc__)
    drive, folder = sys.argv[1].upper(), os.path.abspath(sys.argv[2])
    if not os.path.isdir(folder):
        sys.exit('with_drive: no folder ' + folder)
    if folder[:2].upper() == drive:
        sys.exit('with_drive: %s is on %s itself' % (folder, drive))
    k = ctypes.WinDLL('kernel32', use_last_error=True)
    target = '\\??\\' + folder.rstrip('\\')
    if remove:
        done = k.DefineDosDeviceW(RAW | REMOVE | EXACT, drive, target)
        print('with_drive: %s no longer means %s' % (drive, folder) if done else 'with_drive: nothing to take away')
        return 0 if done else 1
    if not k.DefineDosDeviceW(RAW, drive, target):
        sys.exit('with_drive: DefineDosDevice failed (%d)' % ctypes.get_last_error())
    try:
        if sorted(os.listdir(drive + '\\')) != sorted(os.listdir(folder)):
            sys.exit('with_drive: %s does not show %s here' % (drive, folder))
        return subprocess.run(sys.argv[3:]).returncode
    finally:
        k.DefineDosDeviceW(RAW | REMOVE | EXACT, drive, target)


if __name__ == '__main__':
    sys.exit(main())
