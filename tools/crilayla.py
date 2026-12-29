#!/usr/bin/env python3
"""Port 1321 (PES18-NX, JohnJames29, 2026-12-27: its tools/pes18_crilayla_shaders.py, rewritten): the CRILAYLA-compressed entries of
CRI Middleware's CPK archives, which many Xbox 360 games keep their data in (Sonic, Konami's and Capcom's games).

An entry: "CRILAYLA", the unpacked size less 0x100 and the size of the packed stream (little-endian), the stream, and the first 0x100
bytes of the data as they are. The stream is read backwards from its end, the highest bit first, and fills the data from its end:
a 0 bit and a byte, or a 1 bit, 13 bits of distance (less 3) and a length of 3 or more in steps of 2, 3, 5, 8, 8 ... bits.

tools/renut_shader_dump.py --scan looks for shader containers in them. Tested by tools/tests/crilayla_test.py.
"""
import struct

MAGIC = b'CRILAYLA'
PREFIX = 0x100
MOST = 256 << 20  # an entry said to unpack to more is not one


def packed_size(data, at):
    """The bytes the entry at 'at' takes in 'data'; 0 when there is none."""
    if data[at:at + 8] != MAGIC or at + 16 > len(data):
        return 0
    size, packed = struct.unpack_from('<II', data, at + 8)
    whole = 16 + packed + PREFIX
    return whole if size <= MOST and packed and at + whole <= len(data) else 0


def unpack(entry):
    """The data of an entry (packed_size bytes from its magic). ValueError when it is damaged."""
    if packed_size(entry, 0) != len(entry):
        raise ValueError('not a CRILAYLA entry')
    size, packed = struct.unpack_from('<II', entry, 8)
    out = bytearray(PREFIX + size)
    out[:PREFIX] = entry[16 + packed:]
    stream = bytes(entry[16:16 + packed])[::-1] + b'\0\0\0'
    end, at, top = packed * 8, 0, PREFIX + size  # bits; out[top:] is done

    def bits(n):  # n <= 13: within three bytes
        nonlocal at
        first = at >> 3
        word = stream[first] << 16 | stream[first + 1] << 8 | stream[first + 2]
        word = word >> (24 - (at & 7) - n) & (1 << n) - 1
        at += n
        if at > end:
            raise ValueError('the packed stream ends early')
        return word

    while top > PREFIX:
        if not bits(1):
            top -= 1
            out[top] = bits(8)
            continue
        distance = bits(13) + 3
        length = 3
        for width in (2, 3, 5):
            step = bits(width)
            length += step
            if step != (1 << width) - 1:
                break
        else:
            step = 255
            while step == 255:
                step = bits(8)
                length += step
        if top + distance > len(out) or top - length < PREFIX:
            raise ValueError('a copy from or to outside the data')
        for _ in range(length):  # a byte at a time: the copy may read what it wrote
            top -= 1
            out[top] = out[top + distance]
    return bytes(out)


def entries(data):
    """Each entry of 'data' unpacked, or None for one that is damaged."""
    at = data.find(MAGIC)
    while at >= 0:
        whole = packed_size(data, at)
        if whole:
            try:
                yield unpack(data[at:at + whole])
            except ValueError:
                whole = 0
                yield None
        at = data.find(MAGIC, at + (whole or len(MAGIC)))
