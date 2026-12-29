#!/usr/bin/env python3
"""Port 1159 (BAO-NX's tools/capture_unpack.py, 2026-12-26): a frame capture's capture.pack (render/draw.cpp, key
renut_capture_pack) into the files it holds. frame_capture_read.py does it by itself.

  python tools/capture_unpack.py <a capture's folder, or the captures folder>

An entry: "BCP1", u32 length of the name, u64 length of the data (little-endian), the name, the data. A file already there
is left alone; an entry cut short (the program ended while writing it) is reported and ends the unpacking. A name with a
folder in it is refused.
"""
import os
import struct
import sys

PACK = 'capture.pack'


def unpack(folder):
    """Unpacks folder/capture.pack. Returns (entries, message or None)."""
    path = os.path.join(folder, PACK)
    if not os.path.isfile(path):
        return 0, None
    n, size = 0, os.path.getsize(path)
    with open(path, 'rb') as f:
        while True:
            head = f.read(16)
            if not head:
                return n, None
            if len(head) < 16 or head[:4] != b'BCP1':
                return n, '%s: no entry at byte %d' % (path, f.tell() - len(head))
            name_bytes, data_bytes = struct.unpack('<IQ', head[4:])
            if name_bytes > 4096 or f.tell() + name_bytes + data_bytes > size:
                return n, '%s: the entry after %d is cut short' % (path, n)
            name = f.read(name_bytes).decode('utf-8', 'replace')
            if name in ('', '.', '..') or any(c in name for c in '/\\:\0'):
                return n, '%s: the entry after %d has the name %r' % (path, n, name)
            out = os.path.join(folder, name)
            if os.path.exists(out):
                f.seek(data_bytes, 1)
            else:
                data = f.read(data_bytes)
                with open(out, 'wb') as o:
                    o.write(data)
            n += 1


def main():
    if len(sys.argv) != 2 or not os.path.isdir(sys.argv[1]):
        sys.exit(__doc__)
    code = 0
    for folder, _, files in os.walk(sys.argv[1]):
        if PACK in files:
            n, problem = unpack(folder)
            print('%s: %d files%s' % (folder, n, '; ' + problem if problem else ''))
            code |= bool(problem)
    return code


if __name__ == '__main__':
    sys.exit(main())
