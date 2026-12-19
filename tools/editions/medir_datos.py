# -*- coding: utf-8 -*-
# One NRO for every edition. The NRO carries the European code (PAL Spanish) and reads the data of each player's
# default.xex: the other editions' data have to be moved to the European layout. This MEASURES it: it aligns the data
# sections (.rdata, .data and the embsec_ ones) of another edition with the Spanish ones, with the pointers (words between
# 0x82000000 and 0x82D00000) masked to align, and counts:
#   - words equal as they are;
#   - pointers that match once translated with their target's displacement (the table would move them);
#   - what is still different (the edition's own data), with samples.
# Usage: medir_datos.py <PAL Spanish image> <other image> [section...]
import bisect, difflib, struct, sys

BASE = 0x82000000
FIN = 0x82D00000


def secciones(img):
    pe = struct.unpack_from('<I', img, 0x3c)[0]
    n = struct.unpack_from('<H', img, pe + 6)[0]
    opt = struct.unpack_from('<H', img, pe + 20)[0]
    s = pe + 24 + opt
    out = []
    for i in range(n):
        nombre = img[s:s + 8].rstrip(b'\0').decode()
        vs, va = struct.unpack_from('<II', img, s + 8)
        out.append((nombre, BASE + va, vs))
        s += 40
    return out


def palabras(img, a, n):
    o = a - BASE
    return list(struct.unpack_from('>%dI' % (n // 4), img, o))


def es_puntero(w):
    return BASE <= w < FIN


def alinear(x, y, ventana=4096, ancla=16):
    """Equal runs (i, j, n) between two almost equal word lists, with the pointers masked: it goes on in
    parallel and, where they stop matching, the next run of `ancla` words of x is looked for in y (up to `ventana`
    words ahead), and the other way round. Fast for sections with a few gaps or insertions."""
    tx = [0xFFFFFFFF if es_puntero(w) else w for w in x]
    ty = [0xFFFFFFFF if es_puntero(w) else w for w in y]
    bloques = []
    i = j = 0
    nx, ny = len(tx), len(ty)
    while i < nx and j < ny:
        k = 0
        while i + k < nx and j + k < ny and tx[i + k] == ty[j + k]:
            k += 1
        if k:
            bloques.append(difflib.Match(i, j, k))
            i += k
            j += k
            continue
        # resynchronise: the pair (a, b) with the smallest jump di + dj whose next `ancla` words are equal (and not
        # all zero), with different jumps on each side (the USA edition's region strings are shorter)
        huellas = {}
        for b in range(j, min(j + ventana, ny - ancla + 1)):
            t = tuple(ty[b:b + ancla])
            if any(t):
                huellas.setdefault(t, b)
        mejor = None
        for a in range(i, min(i + ventana, nx - ancla + 1)):
            b = huellas.get(tuple(tx[a:a + ancla]))
            if b is not None and (mejor is None or (a - i) + (b - j) < (mejor[0] - i) + (mejor[1] - j)):
                mejor = (a, b)
            if mejor and a - i > (mejor[0] - i) + (mejor[1] - j):
                break
        if not mejor:
            break
        i, j = mejor
    return bloques


def main():
    a = open(sys.argv[1], 'rb').read()
    b = open(sys.argv[2], 'rb').read()
    sa = {(n, i): (ad, sz) for i, (n, ad, sz) in enumerate(secciones(a))}
    sb = {(n, i): (ad, sz) for i, (n, ad, sz) in enumerate(secciones(b))}
    pedir = sys.argv[3:] or ['.rdata', '.data', '.embsec_']
    # First, the runs of every data section (to translate pointers to any of them).
    tramos = []  # (dir_otra, dir_esp, n_palabras)
    por_seccion = {}
    for clave, (ad_a, sz_a) in sa.items():
        if clave[0] not in pedir or clave not in sb:
            continue
        ad_b, sz_b = sb[clave]
        x = palabras(a, ad_a, sz_a & ~3)
        y = palabras(b, ad_b, sz_b & ~3)
        if ad_a == ad_b and len(x) == len(y):  # .data of the western ones: same address and size
            bl = [difflib.Match(0, 0, len(x))]
        else:
            bl = alinear(x, y)
        por_seccion[clave] = (ad_a, ad_b, x, y, bl)
        for m in bl:
            tramos.append((ad_b + 4 * m.b, ad_a + 4 * m.a, m.size))
    tramos.sort()
    inicios = [t[0] for t in tramos]

    def traducir(w):  # address of the other edition -> Spanish, by the run that contains it
        k = bisect.bisect_right(inicios, w) - 1
        if k >= 0 and w < tramos[k][0] + 4 * tramos[k][2]:
            return w - tramos[k][0] + tramos[k][1]
        return None

    total = {'iguales': 0, 'punteros_bien': 0, 'punteros_a_codigo': 0, 'distintas': 0, 'sin_pareja': 0}
    for clave, (ad_a, ad_b, x, y, bl) in sorted(por_seccion.items(), key=lambda t: t[1][0]):
        c = dict.fromkeys(total, 0)
        cubiertas = 0
        muestras = []
        for m in bl:
            cubiertas += m.size
            for k in range(m.size):
                wa, wb = x[m.a + k], y[m.b + k]
                if wa == wb and not es_puntero(wa):
                    c['iguales'] += 1
                elif es_puntero(wa) and es_puntero(wb):
                    t = traducir(wb)
                    if t == wa:
                        c['punteros_bien'] += 1
                    elif wa == wb:
                        c['iguales'] += 1
                    else:
                        c['punteros_a_codigo'] += 1  # .text or another: the function map is needed
                else:
                    c['distintas'] += 1
                    if len(muestras) < 6:
                        muestras.append(f'{ad_a + 4 * (m.a + k):08X}: {wa:08X} / {wb:08X}')
        c['sin_pareja'] = len(x) - cubiertas
        for k in total:
            total[k] += c[k]
        print(f'{clave[0]:9s} {ad_a:08X}+{4 * len(x):X}: {c}; samples {muestras}')
    print('TOTAL', total)


if __name__ == '__main__':
    main()


def punteros_a_codigo(a, b):
    """Pairs (other, Spanish) of the pointers to .text of the data sections, to check that they form a map."""
    import collections
    pares = collections.Counter()
    sa = secciones(a)
    sb = secciones(b)
    texto_a = [(ad, sz) for n, ad, sz in sa if n == '.text'][0]
    for (na, ada, sza), (nb, adb, szb) in zip(sa, sb):
        if na not in ('.data',) or ada != adb or sza != szb:
            continue
        x = palabras(a, ada, sza & ~3)
        y = palabras(b, adb, szb & ~3)
        for wa, wb in zip(x, y):
            if wa != wb and texto_a[0] <= wa < texto_a[0] + texto_a[1]:
                pares[(wb, wa)] += 1
    return pares
