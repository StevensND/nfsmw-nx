"""Port 2095 (2026-12-29, found by the Unleashed port's session): is the PC's uam older than its source?

The tools that make prebuilt DKSH (deko3d_shaders.py, deko3d_variant_cache.py) call out/deko3d_tools/uam-build/uam, which nothing builds again when
app/thirdparty/uam changes: the base's own was from before uam patches 38 to 43 for a day. The program's compiler had them, so prebuilt and made
shaders differed (the same picture; vertex shaders about 4 % bigger). warn() says so, once, and changes nothing."""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KINDS = ('.c', '.cc', '.cpp', '.h', '.hpp', '.inl', '.y', '.yy', '.l', '.ll', '.py')


def newest_source(folder):
    """(time, path) of the newest source file"""
    best = (0.0, '')
    for d, dirs, files in os.walk(folder):
        dirs[:] = [x for x in dirs if x not in ('test', 'tests')]
        for f in files:
            if f.endswith(KINDS) or f == 'CMakeLists.txt':
                p = os.path.join(d, f)
                best = max(best, (os.path.getmtime(p), p))
    return best


def warn(uam, folder=os.path.join(ROOT, 'app', 'thirdparty', 'uam'), out=sys.stderr):
    """True (and a line) when the tool is older than its source"""
    try:
        when, path = newest_source(folder)
        if not path or os.path.getmtime(uam) >= when:
            return False
    except OSError:
        return False  # (no tool or no source here: the caller says what is missing)
    print('warning: %s is older than its source (%s): build it again (tools/deko3d_build_tools.sh, or ninja -C out/deko3d_tools/uam-build uam_tool), '
          'or prebuilt shaders miss its newest patches' % (os.path.relpath(uam, ROOT) if uam.startswith(ROOT) else uam, os.path.relpath(path, folder)), file=out)
    return True
