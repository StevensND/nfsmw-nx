# -*- coding: utf-8 -*-
# One NRO for every edition (docs/editions.md): the recipe that moves the data of another edition's default.xex to the
# PAL Spanish layout, the one the NRO's code expects.
#
# For each data section (.rdata, .data, .tls, .idata, .XBLD, .XEXID) the edition's is aligned with the Spanish one
# (medir_datos.alinear, with the pointers masked; the gaps are refined with difflib and, if they have the same length in
# both, paired word by word) and each Spanish word comes out in one of these ways:
#   - copy: the edition's word as it is (equal, or different without being a pointer: what is the edition's own);
#   - pointer: the edition's word plus an addend (the difference in position of its target);
#   - absolute: a pointer the edition does not have at that place, written as a Spanish address;
#   - without a source: content the edition does not have (a table only the Spanish one has): the Spanish value, which the
#     NRO's Spanish code uses (some tens of constants and short codes an edition).
# Apart from that, the recipe only has positions, lengths, addends and addresses.
#
# Format (big-endian, for the NRO): "NFSREC01", fingerprint (32 bytes, SHA-256 of the default.xex if given), n_copies,
# n_points, n_absolutes; copies (destination, source, words), points (destination, signed addend), absolutes (destination,
# value). The sources are addresses of the edition's image AS IT WAS LOADED (the NRO reads them from an earlier copy).
#
# Usage: receta.py <Spanish image> <edition image> <output.rec> [--sha <hex of the default.xex>]
#        receta.py --comprobar <Spanish image> <edition image> <recipe.rec>
import difflib, struct, sys

import medir_datos as md

SECCIONES = ('.rdata', '.data', '.tls', '.idata', '.XBLD', '.XEXID')
BASE = md.BASE


def secciones_por_nombre(img):
    out = {}
    for n, ad, sz in md.secciones(img):
        if n in SECCIONES:
            out[n] = (ad, sz & ~3)
    return out


def afinar(x, y, bloques, tope=4_000_000):
    """Fills the gaps between blocks: difflib in the gap and, in what is left of equal length, word by word."""
    pares = []  # (i, j) one to one
    for b in bloques:
        pares.extend((b.a + k, b.b + k) for k in range(b.size))
    pares.sort()
    out = []
    pi = pj = 0
    fin = [(len(x), len(y))]
    for (i, j) in pares + fin:
        if i > pi or j > pj:
            gx, gy = x[pi:i], y[pj:j]
            # with the same length it is compared finely too (a word put in at the start and another taken out at the
            # end measure the same and, word by word, all would be out of step); word by word only if it is large
            if len(gx) == len(gy) and len(gx) * len(gy) > tope:
                out.extend((pi + k, pj + k) for k in range(len(gx)))
            elif gx and gy and len(gx) * len(gy) <= tope:
                tx = [0xFFFFFFFF if md.es_puntero(w) else w for w in gx]
                ty = [0xFFFFFFFF if md.es_puntero(w) else w for w in gy]
                sm = difflib.SequenceMatcher(None, tx, ty, autojunk=False)
                for op, a1, a2, b1, b2 in sm.get_opcodes():
                    if op == 'equal':
                        out.extend((pi + a1 + k, pj + b1 + k) for k in range(a2 - a1))
                    elif op == 'replace' and a2 - a1 == b2 - b1:
                        # only compatible words (pointer with pointer, number with number)
                        out.extend((pi + a1 + k, pj + b1 + k) for k in range(a2 - a1)
                                   if md.es_puntero(gx[a1 + k]) == md.es_puntero(gy[b1 + k]))
        if (i, j) != fin[0]:
            out.append((i, j))
        pi, pj = i + 1, j + 1
    out.sort()
    return out


def generar(esp, ed):
    se, sd = secciones_por_nombre(esp), secciones_por_nombre(ed)
    por_seccion = {}
    tramos = []  # (edition address, Spanish address, words) to translate pointers of an edition to the Spanish one
    for n in SECCIONES:
        if n not in se or n not in sd:
            continue
        (ae, ne), (ad_, nd) = se[n], sd[n]
        x = md.palabras(esp, ae, ne)
        y = md.palabras(ed, ad_, nd)
        if ae == ad_ and len(x) == len(y):
            pares = [(k, k) for k in range(len(x))]
        else:
            # only the fast aligner's long blocks as anchors (in the Asian editions' own area, full
            # of repeated values, it catches short runs at the wrong place); what is in between, with difflib
            pares = afinar(x, y, [b for b in md.alinear(x, y) if b.size >= 256], tope=400_000_000)
        por_seccion[n] = (ae, ad_, x, y, pares)
        # contiguous runs for the translation
        ini = None
        for (i, j) in pares:
            if ini and i == ini[0] + ini[2] and j == ini[1] + ini[2]:
                ini[2] += 1
            else:
                if ini:
                    tramos.append((ad_ + 4 * ini[1], ae + 4 * ini[0], ini[2]))
                ini = [i, j, 1]
        if ini:
            tramos.append((ad_ + 4 * ini[1], ae + 4 * ini[0], ini[2]))
    copias, puntos, absolutas, sin_origen, propias = [], [], [], [], []
    for n, (ae, ad_, x, y, pares) in por_seccion.items():
        emparejada = [None] * len(x)
        for (i, j) in pares:
            emparejada[i] = j
        run = None
        for i, j in enumerate(emparejada):
            de = ae + 4 * i
            if j is not None and md.es_puntero(x[i]) != md.es_puntero(y[j]):
                j = None  # a pointer paired with a number is not its pair
            if j is None:
                # without a pair in the edition, the Spanish value (the NRO's Spanish code uses it; if it were not written,
                # the edition's bytes at that address would stay)
                absolutas.append((de, x[i]))
                if not md.es_puntero(x[i]) and x[i] != 0:
                    sin_origen.append((de, x[i]))
                run = None
                continue
            wo = y[j]
            if wo != x[i] and md.es_puntero(x[i]) and md.es_puntero(wo):
                puntos.append((de, (x[i] - wo) & 0xFFFFFFFF))
            elif wo != x[i]:
                propias.append((de, x[i], wo))
            if run and de == run[0] + 4 * run[2] and ad_ + 4 * j == run[1] + 4 * run[2]:
                run[2] += 1
            else:
                run = [de, ad_ + 4 * j, 1]
                copias.append(run)
    # The region's three strings (the region code's, its area and the product number: "EuropeSpan", "EU",
    # "SCED_00000" in the Spanish one; "America", "NA", "SLUS_21351" in the USA one), the three after "... is kinky!\n" in
    # every edition: the edition's, copied to the Spanish places (the game writes the region in the
    # registry and uses them for its names). If the edition's is longer than the Spanish place, it is cut.
    for de, ce, do, cd in cadenas_de_region(esp, ed):
        palabras_sitio = (len(ce) + 4) // 4
        palabras_cad = min((len(cd) + 4) // 4, palabras_sitio)
        copias.append([de, do, palabras_cad])
        sin_origen[:] = [s for s in sin_origen if not (de <= s[0] < de + 4 * palabras_sitio)]
    copias.sort()
    return copias, puntos, absolutas, sin_origen, propias


def cadenas_de_region(esp, ed, ancla=b' is kinky!\n\x00'):
    """(Spanish address, Spanish string, edition address, edition string) of the region's three strings."""
    def tres(img):
        se = secciones_por_nombre(img)['.rdata']
        o = img.find(ancla, se[0] - BASE, se[0] - BASE + se[1])
        if o < 0:
            return []
        o = (o + len(ancla) + 3) & ~3
        out = []
        while len(out) < 3:
            while img[o] == 0:
                o += 1
            fin = img.index(b'\0', o)
            out.append((BASE + o, img[o:fin]))
            o = (fin + 4) & ~3
        return out
    a, b = tres(esp), tres(ed)
    if len(a) != 3 or len(b) != 3:
        return []
    return [(a[k][0], a[k][1], b[k][0], b[k][1]) for k in range(3)]


def escribir(ruta, copias, puntos, absolutas, sha):
    with open(ruta, 'wb') as f:
        f.write(b'NFSREC01')
        f.write(bytes.fromhex(sha) if sha else bytes(32))
        f.write(struct.pack('>III', len(copias), len(puntos), len(absolutas)))
        for d, o, n in copias:
            f.write(struct.pack('>III', d, o, n))
        for d, s in puntos:
            f.write(struct.pack('>II', d, s))
        for d, v in absolutas:
            f.write(struct.pack('>II', d, v))


def leer(ruta):
    b = open(ruta, 'rb').read()
    assert b[:8] == b'NFSREC01'
    nc, np_, na = struct.unpack_from('>III', b, 40)
    o = 52
    copias = [struct.unpack_from('>III', b, o + 12 * k) for k in range(nc)]
    o += 12 * nc
    puntos = [struct.unpack_from('>II', b, o + 8 * k) for k in range(np_)]
    o += 8 * np_
    absolutas = [struct.unpack_from('>II', b, o + 8 * k) for k in range(na)]
    return copias, puntos, absolutas


def aplicar(ed, copias, puntos, absolutas):
    """The same the NRO will do: a copy of the loaded image and, over the image, the copies, the points and the absolutes."""
    previa = bytes(ed)
    img = bytearray(ed)
    for d, o, n in copias:
        img[d - BASE:d - BASE + 4 * n] = previa[o - BASE:o - BASE + 4 * n]
    for d, s in puntos:
        w = struct.unpack_from('>I', img, d - BASE)[0]
        struct.pack_into('>I', img, d - BASE, (w + s) & 0xFFFFFFFF)
    for d, v in absolutas:
        struct.pack_into('>I', img, d - BASE, v)
    return img


def comprobar(esp, img):
    se = secciones_por_nombre(esp)
    total = 0
    for n, (ae, ne) in se.items():
        x = md.palabras(esp, ae, ne)
        y = md.palabras(bytes(img), ae, ne)
        d = [(ae + 4 * k, x[k], y[k]) for k in range(len(x)) if x[k] != y[k]]
        total += len(d)
        print(f'  {n:7s} {len(d)} words different from the Spanish one' + (f'; {[f"{a:08X}:{p:08X}/{q:08X}" for a, p, q in d[:5]]}' if d else ''))
    return total


def main():
    if sys.argv[1] == '--comprobar':
        esp = open(sys.argv[2], 'rb').read()
        ed = open(sys.argv[3], 'rb').read()
        img = aplicar(ed, *leer(sys.argv[4]))
        print('after the recipe:')
        comprobar(esp, img)
        return
    esp = open(sys.argv[1], 'rb').read()
    ed = open(sys.argv[2], 'rb').read()
    sha = sys.argv[sys.argv.index('--sha') + 1] if '--sha' in sys.argv else None
    copias, puntos, absolutas, sin_origen, propias = generar(esp, ed)
    escribir(sys.argv[3], copias, puntos, absolutas, sha)
    palabras = sum(c[2] for c in copias)
    print(f'{len(copias)} copies ({palabras} words), {len(puntos)} pointers, {len(absolutas)} absolutes, '
          f'{len(sin_origen)} without a source, {len(propias)} of the edition\'s own')
    if sin_origen:
        print('  without a source:', [f'{d:08X}:{v:08X}' for d, v in sin_origen[:12]])
    if propias:
        print('  own:', [f'{d:08X}:{a:08X}/{b:08X}' for d, a, b in propias[:12]])
    img = aplicar(ed, copias, puntos, absolutas)
    print('check (the image of the edition with the recipe, against the Spanish one):')
    comprobar(esp, img)


if __name__ == '__main__':
    main()
