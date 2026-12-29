#!/usr/bin/env python3
"""Port 753 (pgr4-nx and the base, 2026-12-12): does a BANJO_PGO=use build find its functions in the profile?

GCC identifies a function in a profile by its name, its line and its source file's path as the compiler was given it. A
build of the same sources at another path (another PC, another folder) therefore finds no file-private function at all and
drops most of the rest, and the build says nothing (-Wno-missing-profile and -Wno-coverage-mismatch: a few changed
functions are normal). PGR4's first BOLT-layout build was made that way: 8.81 us a draw on its render thread against 5.2.

This compiles a few of the build's sources again with those warnings on, each into a folder of its own (nothing in the
build changes), and counts what they say. A function changed since the training run is counted too. One that only stands at
another line ("source locations ... have changed") keeps its counts, GCC uses them: it is shown and is no loss (port 2082).

    python tools/pgo_profile_check.py BUILD_DIR [source.cpp ...]      (default: three of the renderer's)
Exit 1 when a source lost a tenth of its functions or more.
"""
import os
import re
import subprocess
import sys
import tempfile

SOURCES = ['render/textures.cpp', 'render/draw.cpp', 'backend/queued.cpp']


def ninja(build):
    """The build's own (another one, MSYS2's, quotes its commands for a POSIX shell)."""
    cache = os.path.join(build, 'CMakeCache.txt')
    m = os.path.isfile(cache) and re.search(r'^CMAKE_MAKE_PROGRAM:\w+=(.+)$', open(cache, encoding='utf-8').read(), re.M)
    if not m or not os.path.isfile(m.group(1).strip()):
        sys.exit('pgo_profile_check: %s is no configured Ninja build folder' % build)
    return m.group(1).strip()


def checked(command, work):
    """The build's command with the warnings on, its object and dependency file under 'work' at the same relative path (the
    profile's file is named by the object's path less -fprofile-prefix-path)."""
    command = command.replace(' -Wno-missing-profile', '').replace(' -Wno-coverage-mismatch', '')
    # tekken6-nx: Ninja quotes the flag when the path has a space ("-fprofile-prefix-path=S:\\...\\Tekken 6\\...").
    command = re.sub(r'"-fprofile-prefix-path=[^"]*"|-fprofile-prefix-path=\S+',
                     lambda m: '"-fprofile-prefix-path=' + work + '"', command)
    return command.replace(' -o ', ' -Wmissing-profile -Wcoverage-mismatch -Wno-error=coverage-mismatch -o ', 1)


def count(text):
    """(functions the profile does not have, functions whose shape changed, the profile file itself missing, functions that
    only moved)."""
    missing = set(re.findall(r"profile for function '([^\n]*?)' not found in profile data", text))
    changed = set(re.findall(r"(?:control flow|number of counters|profile data)[^\n]*?for function "
                             r"'([^\n]*?)'", text)) - missing
    moved = set(re.findall(r"source locations[^\n]*?for function '([^\n]*?)'", text)) - missing - changed
    return len(missing), len(changed), 'profile count data file not found' in text, len(moved)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    build = os.path.abspath(sys.argv[1])
    os.environ.setdefault('DEVKITPRO', 'C:/devkitPro')
    make = ninja(build)
    targets = subprocess.run([make, '-C', build, '-t', 'targets', 'all'], capture_output=True, text=True).stdout
    objects = re.findall(r'^(\S+\.obj): ', targets, re.M)
    bad = False
    for source in sys.argv[2:] or SOURCES:
        obj = [o for o in objects if o.replace('\\', '/').endswith('/' + source + '.obj')]
        if len(obj) != 1:
            print('%s: %d objects of that name in the build' % (source, len(obj)))
            bad = True
            continue
        command = subprocess.run([make, '-C', build, '-t', 'commands', '-s', obj[0]], capture_output=True,
                                 text=True).stdout.strip().split('\n')[-1]
        if '-fprofile-use' not in command:
            sys.exit('%s is no BANJO_PGO=use build' % build)
        with tempfile.TemporaryDirectory() as work:
            os.makedirs(os.path.join(work, os.path.dirname(obj[0])), exist_ok=True)
            r = subprocess.run(checked(command, work), cwd=work, capture_output=True, text=True)
            made = os.path.isfile(os.path.join(work, obj[0]))
            functions = 0
            if made:
                nm = subprocess.run(['C:/devkitPro/devkitA64/bin/aarch64-none-elf-gcc-nm', '--defined-only',
                                     os.path.join(work, obj[0])], capture_output=True, text=True).stdout
                functions = len(re.findall(r' [TtWw] ', nm))
        missing, changed, no_file, moved = count(r.stdout + r.stderr)
        lost = no_file or not made or (missing + changed) * 10 >= max(functions, 1)
        bad |= lost
        print('%-22s %4d functions, %3d not in the profile, %3d changed since, %3d only moved%s%s' % (
            source, functions, missing, changed, moved, ', NO PROFILE FILE' if no_file else '', '   LOST' if lost else ''))
        if not made:
            print((r.stdout + r.stderr)[-600:])
    if bad:
        print('The profile does not fit this build: trained at other paths (docs/building.md, section 4), or before a '
              'large change.')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
