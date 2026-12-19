# -*- coding: utf-8 -*-
# One NRO for every edition (docs/editions.md): compares the code of another edition with the PAL Spanish one function by
# function. The functions come from each image's .pdata (start and length); each is normalised as in emparejar.py (jump
# targets and immediates masked) and the two lists are aligned. Prints the edition's functions that have no equal in the
# Spanish one. Usage: comparar_funciones.py <edition>
import difflib, hashlib, struct, sys
import numpy as np
from emparejar import BASE, normalizar


def funciones(img):
    pe = struct.unpack_from('<I', img, 0x3c)[0]
    ns = struct.unpack_from('<H', img, pe + 6)[0]
    so = pe + 24 + struct.unpack_from('<H', img, pe + 20)[0]
    for k in range(ns):
        if img[so + 40 * k:so + 40 * k + 8].rstrip(bytes(1)) == b'.pdata':
            tam, ini = struct.unpack_from('<II', img, so + 40 * k + 8)
    fs = []
    for o in range(ini, ini + tam, 8):
        a, bits = struct.unpack_from('>II', img, o)
        n = (bits >> 8) & 0x3FFFFF
        if a and n:
            fs.append((a, n))
    fs.sort()
    return fs


def huella(img, a, n):
    w = np.frombuffer(img, dtype='>u4', count=n, offset=a - BASE).astype(np.uint32)
    return hashlib.blake2b(normalizar(w).tobytes(), digest_size=8).digest()


def alinear(esp, ed):
    """The functions of the two images and the runs of the alignment (SequenceMatcher.get_opcodes)."""
    fe, fo = funciones(esp), funciones(ed)
    he = [huella(esp, a, n) for a, n in fe]
    ho = [huella(ed, a, n) for a, n in fo]
    return fe, fo, difflib.SequenceMatcher(None, he, ho, autojunk=False).get_opcodes()


def main():
    esp = open('pal_es/imagen.bin', 'rb').read()
    ed = open(sys.argv[1] + '/imagen.bin', 'rb').read()
    fe, fo, tramos = alinear(esp, ed)
    total = 0
    for tag, i1, i2, j1, j2 in tramos:
        if tag == 'equal':
            continue
        total += j2 - j1
        es_ = ' '.join(f'{a:08X}({n})' for a, n in fe[i1:i2])
        ot = ' '.join(f'{a:08X}({n})' for a, n in fo[j1:j2])
        print(f'{tag:8s} es: {es_ or "-"}  |  {sys.argv[1]}: {ot or "-"}')
    print(f'functions: es {len(fe)}, {sys.argv[1]} {len(fo)}; different in {sys.argv[1]}: {total}')


if __name__ == '__main__':
    main()
