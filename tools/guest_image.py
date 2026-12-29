"""Port 1043 (spongebob-nx F10, Street12-NX F7, sims3-nx F3 and F4; 2026-12-26): what the steps of tools/post_codegen.py need to know about a
guest image whose code is not at 82xxxxxx, or whose PE header does not say where it is loaded, or that other modules call.

  - load base: the code generator's own (REX_IMAGE_BASE in <project>_pch.h). A module that XexLoadImage loads keeps the linker's base in its
    PE header (global.xex: 88000000) while its XEX puts it somewhere else (88200000).
  - entry point: the PE header's, at that base (tools/leaf_dead_stores.py had another game's as a constant).
  - XEX exports: the functions another module gets by ordinal. The table holds offsets from the image's base, so no word of the image names
    their addresses and they looked as if nothing called them.
  - code addresses: the pattern for an address in the port's sources and lists, by what the function table (<project>_init.cpp) holds.
"""
import glob
import os
import re
import struct

XEX_EXPORT_MAGIC = struct.pack('>3I', 0x48000000, 0x00485645, 0x48000000)
ANY_CODE = r'(?<![0-9A-Fa-f])([89][0-9A-Fa-f]{7})(?![0-9A-Fa-f])'  # for a reader that keeps only addresses of functions it knows


def pch_image_base(pch):
    """REX_IMAGE_BASE in the text of a generated precompiled header, or None."""
    m = re.search(r'#define REX_IMAGE_BASE (0x[0-9A-Fa-f]+)', pch)
    return int(m.group(1), 16) if m else None


def gen_image_base(gen):
    """The same for a folder of generated files, or None."""
    for path in glob.glob(os.path.join(gen, '*_pch.h')):
        base = pch_image_base(open(path, encoding='utf-8').read())
        if base is not None:
            return base
    return None


def pe_header(image):
    """The offset of the PE signature in the image, or None."""
    if len(image) < 0x40 or image[:2] != b'MZ':
        return None
    pe = struct.unpack_from('<I', image, 0x3C)[0]
    return pe if image[pe:pe + 4] == b'PE\0\0' and pe + 24 + 32 <= len(image) else None


def image_base(image, load_base=None):
    """Where the image is loaded: load_base (the generated header's) when it is known, or the PE header's."""
    if load_base is not None:
        return load_base
    base = struct.unpack_from('<I', image, pe_header(image) + 24 + 28)[0]
    # pgr3-nx (2026-11-30): XDK 2.0.2099's linker left the PE header's ImageBase at 0x00400000 (Project Gotham Racing 3,
    # title update 5 too); the XEX loads every executable at 0x82000000. Only the RVAs are the PE header's to give.
    return base if 0x80000000 <= base < 0xA0000000 else 0x82000000


def entry_point(image, load_base=None):
    """The guest address of the image's entry point, or None (no PE header, or a module without one)."""
    pe = pe_header(image)
    if pe is None:
        return None
    rva = struct.unpack_from('<I', image, pe + 24 + 16)[0]
    return (image_base(image, load_base) + rva) & 0xFFFFFFFF if rva else None


def xex_exports(image, load_base=None):
    """The guest addresses in the image's XEX export tables (xex2_export_table, as sdk/src/system/user_module.cpp reads it: the magic, the
    image base's high half at +20h, the count at +24h, the first ordinal, an offset from the base per ordinal from +2Ch)."""
    if pe_header(image) is None:
        return []
    base, found = image_base(image, load_base), []
    at = image.find(XEX_EXPORT_MAGIC)
    while at >= 0:
        if at % 4 == 0 and at + 0x2C <= len(image):
            high, count = struct.unpack_from('>2I', image, at + 0x20)
            if high == base >> 16 and 0 < count < 65536 and at + 0x2C + 4 * count <= len(image):
                found += [base + o for o in struct.unpack_from('>%dI' % count, image, at + 0x2C) if o]
        at = image.find(XEX_EXPORT_MAGIC, at + 4)
    return found


def code_address_re(gen):
    """The guest code addresses a source names (port 144, tw2de_nx's: 82xxxxxx, and 83xxxxxx too where the function table has entries there:
    TW2's sub_833C2518 ...). Port 1043 (sims3-nx): any address from 80000000 on where it has entries at 84000000 or above (a title that is
    a DLL at 88000000). A tree without such entries reads the sources as before (an 83xxxxxx number there is not a function)."""
    wide = False
    for path in glob.glob(os.path.join(gen, '*_init.cpp')):
        text = open(path, encoding='utf-8', errors='ignore').read()
        if re.search(r'\{ 0x(?:8[4-9A-Fa-f]|9)[0-9A-Fa-f]{6,7},', text):
            return ANY_CODE
        wide = wide or re.search(r'\{ 0x83[0-9A-Fa-f]{6},', text) is not None
    return (r'(?<![0-9A-Fa-f])(8[23][0-9A-Fa-f]{6})(?![0-9A-Fa-f])' if wide else r'(?<![0-9A-Fa-f])(82[0-9A-Fa-f]{6})(?![0-9A-Fa-f])')
