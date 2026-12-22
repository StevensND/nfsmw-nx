# -*- coding: utf-8 -*-
# One NRO for every edition (docs/editions.md): the code of another edition that the PAL Spanish one does not have, moved to
# the PAL Spanish layout so that it can be translated inside the NRO.
#
# The edition's functions without an equal in the Spanish one (comparar_funciones.py) are relocated to a free area of the
# image (after .XBLD): internal jumps do not change; calls to other functions go to their Spanish equal (or to the
# transplanted one, if it is transplanted too); the addresses the code forms with lis + addi/ori/load are followed by
# register and taken to the Spanish ones with the data recipe (receta.py); the jump tables inside the function point at
# the copy. Checks: what the alignment pairs with the Spanish function has to come out the same as in it; and if the
# function relocated over its own Spanish address comes out identical to the Spanish one, there is nothing to transplant
# (it only changed place).
#
# Usage: trasplante.py <edition> (the report only; trasplantes_todos.py writes the result)
import bisect, difflib, json, struct, sys
import numpy as np
from emparejar import BASE, normalizar
from comparar_funciones import alinear
import receta as r

# Integer register writes by instruction (a superset: when in doubt, it counts as written)
RA_DEST_31 = {28, 60, 444, 412, 316, 124, 284, 476, 24, 536, 792, 824, 26, 954, 922, 986, 27, 539, 794, 826, 827, 58}
SIN_GPR_31 = {151, 215, 407, 663, 727, 149, 918, 662, 150, 214, 983, 0, 32, 467, 144, 278, 54, 86, 982, 598, 854, 4, 68,
              1014, 246, 231, 487, 199, 167, 135, 455, 135, 103, 359, 519, 551, 7, 39, 71, 6, 38, 647, 679, 711, 743}
ACT_RA_31 = {183, 247, 439, 181, 695, 759, 55, 119, 311, 375, 53, 567, 631, 373}  # forms that update rA
CARGA_FP_ACT_31 = {567, 631}


def escribe(w):
    op = w >> 26
    rd, ra = (w >> 21) & 31, (w >> 16) & 31
    if op in (7, 8, 12, 13, 14, 15):
        return {rd}
    if op in (20, 21, 23, 24, 25, 26, 27, 28, 29, 30):
        return {ra}
    if op == 31:
        xo = (w >> 1) & 0x3FF
        if xo in RA_DEST_31:
            return {ra}
        if xo in ACT_RA_31:
            return {ra} if xo in CARGA_FP_ACT_31 or xo in (183, 247, 439, 181, 695, 759) else {ra, rd}
        if xo in SIN_GPR_31:
            return set()
        return {rd}
    if 32 <= op <= 55:
        s = set()
        if op in (32, 33, 34, 35, 40, 41, 42, 43):
            s.add(rd)
        if op == 46:
            s |= set(range(rd, 32))
        if op & 1 and op != 47:  # update
            s.add(ra)
        return s
    if op == 58:
        return {rd} | ({ra} if w & 3 == 1 else set())
    if op == 62:
        return {ra} if w & 3 == 1 else set()
    return set()


def sx16(v):
    return v - 0x10000 if v & 0x8000 else v


def usos_lis(w, saltar=()):
    """The uses of each lis (by the index of the lis): [(index, kind)], followed by register."""
    altos = {}
    usos = {}
    for i in range(len(w)):
        if i in saltar:
            continue
        x = w[i]
        op = x >> 26
        rd, ra = (x >> 21) & 31, (x >> 16) & 31
        enlazado = None
        if op == 14 and ra in altos:
            enlazado = (altos[ra], 'addi')
        elif op == 24 and rd in altos:  # ori rA,rS,UIMM: the source is rS (bits 21-25)
            enlazado = (altos[rd], 'ori')
        elif 32 <= op <= 55 and ra in altos and ra != 0:
            enlazado = (altos[ra], 'd')
        elif op in (58, 62) and ra in altos and ra != 0:
            enlazado = (altos[ra], 'ds')
        if enlazado:
            usos.setdefault(enlazado[0], []).append((i, enlazado[1]))
        for reg in escribe(x):
            altos.pop(reg, None)
        if op == 15 and ra == 0:
            altos[rd] = i
    return usos


def direccion_de(w, il, i, tipo):
    alto = (w[il] & 0xFFFF) << 16
    lo = w[i] & (0xFFFC if tipo == 'ds' else 0xFFFF)
    return (alto | lo) if tipo == 'ori' else (alto + sx16(lo)) & 0xFFFFFFFF


def palabras(img, a, n):
    return list(struct.unpack_from(f'>{n}I', img, a - BASE))


def ejecutables(img):
    pe = struct.unpack_from('<I', img, 0x3c)[0]
    ns = struct.unpack_from('<H', img, pe + 6)[0]
    so = pe + 24 + struct.unpack_from('<H', img, pe + 20)[0]
    out = []
    for k in range(ns):
        tam, dir_ = struct.unpack_from('<II', img, so + 40 * k + 8)
        if struct.unpack_from('<I', img, so + 40 * k + 36)[0] & 0x20000000 and dir_ + tam <= len(img):
            out.append((BASE + dir_, tam // 4))
    return out


K_HUELLA = 12


def huellas_codigo(img):
    """Fingerprint of K_HUELLA normalised instructions -> address, only those that appear once."""
    vistas = {}
    for a, n in ejecutables(img):
        w = normalizar(np.frombuffer(img, dtype='>u4', count=n, offset=a - BASE).astype(np.uint32))
        h = np.zeros(n - K_HUELLA + 1, dtype=np.uint64)
        for j in range(K_HUELLA):
            h = h * np.uint64(1000003) ^ w[j:n - K_HUELLA + 1 + j].astype(np.uint64)
        u, idx, cnt = np.unique(h, return_index=True, return_counts=True)
        for hv, i, c in zip(u.tolist(), idx.tolist(), cnt.tolist()):
            vistas[hv] = None if (c > 1 or hv in vistas) else a + 4 * i
    return vistas


def huella_en(img, a):
    w = normalizar(np.frombuffer(img, dtype='>u4', count=K_HUELLA, offset=a - BASE).astype(np.uint32))
    h = 0
    for j in range(K_HUELLA):
        h = ((h * 1000003) & 0xFFFFFFFFFFFFFFFF) ^ int(w[j])
    return h


class Mapa:
    def __init__(self, fe, fo, tramos, copias, esp=None, ed=None):
        self.ed = ed
        self.esp = esp
        self.huellas = huellas_codigo(esp) if esp is not None else {}
        self.ejec_ed = ejecutables(ed) if ed is not None else []
        self.propios = []  # data only the edition has: (ed, ed_fin, nueva)
        self.zona_datos = None
        self.xref = {}  # data address of the edition -> Spanish, from the lis + use of the equal functions
        self.xref_orden = []
        self.a_ceros = set()  # addresses in zero areas that only the recipe resolved (not to be trusted)
        self.cod = []
        for tag, i1, i2, j1, j2 in tramos:
            if tag == 'equal':
                for k in range(i2 - i1):
                    (ae, ne), (ao, no) = fe[i1 + k], fo[j1 + k]
                    self.cod.append((ao, ao + 4 * no, ae))
        self.cod.sort()
        self.dat = sorted((o, o + 4 * n, d) for d, o, n in copias)
        if esp is not None and ed is not None:
            self.construir_xref(esp, ed, fe, fo, tramos)
        self.tras = []  # (ed, ed_fin, nueva)

    def construir_xref(self, esp, ed, fe, fo, tramos):
        """The data addresses the equal functions form, in both editions at once: the real data map
        (the recipe is no use in the zero areas, with nothing to align)."""
        malas = set()
        for tag, i1, i2, j1, j2 in tramos:
            if tag != 'equal':
                continue
            for k in range(i2 - i1):
                (ae, ne), (ao, no) = fe[i1 + k], fo[j1 + k]
                ws, wo = palabras(esp, ae, ne), palabras(ed, ao, no)
                us = usos_lis(ws)
                uo = usos_lis(wo)
                for il, lista in uo.items():
                    ls = us.get(il)
                    if not ls or len(ls) != len(lista):
                        continue
                    for (i, tipo), (i_s, tipo_s) in zip(lista, ls):
                        if i != i_s or tipo != tipo_s:
                            continue
                        a = direccion_de(wo, il, i, tipo)
                        b = direccion_de(ws, il, i, tipo)
                        if not (BASE <= a < BASE + 0xD00000) or self.es_codigo(a):
                            continue
                        if self.xref.get(a, b) != b:
                            malas.add(a)
                        self.xref[a] = b
        for a in malas:
            del self.xref[a]
        self.xref_orden = sorted(self.xref)

    def dato_xref(self, a):
        """The Spanish address by the code's references: the same, or the neighbours' if both (below
        and above, within 0x400) give the same displacement."""
        if a in self.xref:
            return self.xref[a]
        i = bisect.bisect_left(self.xref_orden, a)
        if 0 < i < len(self.xref_orden):
            lo, hi = self.xref_orden[i - 1], self.xref_orden[i]
            d1, d2 = self.xref[lo] - lo, self.xref[hi] - hi
            if d1 == d2 and a - lo < 0x400 and hi - a < 0x400:
                return a + d1
        return None

    @staticmethod
    def _buscar(lista, a):
        i = bisect.bisect_right(lista, (a, 0xFFFFFFFF, 0xFFFFFFFF)) - 1
        if i >= 0 and lista[i][0] <= a < lista[i][1]:
            return lista[i][2] + (a - lista[i][0])
        return None

    def es_codigo(self, a):
        return any(b <= a < b + 4 * n for b, n in self.ejec_ed)

    def codigo(self, a, trasplantes=True):
        if trasplantes:
            v = self._buscar(self.tras, a)
            if v is not None:
                return v
        v = self._buscar(self.cod, a)
        if v is None and self.ed is not None and self.es_codigo(a):
            v = self.huellas.get(huella_en(self.ed, a))  # functions without .pdata (leaves, register helpers)
            if v is None:
                v = self.en_hueco(a)
        return v

    def en_hueco(self, a):
        """An address between two equal functions: the edition's gap aligned with the Spanish one."""
        i = bisect.bisect_right(self.cod, (a, 0xFFFFFFFF, 0xFFFFFFFF)) - 1
        if i < 0 or i + 1 >= len(self.cod):
            return None
        e0 = self.cod[i][1]
        e1 = self.cod[i + 1][0]
        s0 = self.cod[i][2] + (self.cod[i][1] - self.cod[i][0])
        s1 = self.cod[i + 1][2]
        if not e0 <= a < e1 or s1 <= s0 or e1 - e0 > 0x4000:
            return None
        we = normalizar(np.frombuffer(self.ed, dtype='>u4', count=(e1 - e0) // 4, offset=e0 - BASE).astype(np.uint32))
        ws = normalizar(np.frombuffer(self.esp, dtype='>u4', count=(s1 - s0) // 4, offset=s0 - BASE).astype(np.uint32))
        k = (a - e0) // 4
        for bs, be, n in difflib.SequenceMatcher(None, ws.tolist(), we.tolist(), autojunk=False).get_matching_blocks():
            if be <= k < be + n:
                return s0 + 4 * (bs + k - be) + (a & 3)
        return None

    def dir(self, a, trasplantes=True):
        if self.es_codigo(a):
            return self.codigo(a, trasplantes)
        v = self.dato_xref(a)
        if v is None:
            v = self._buscar(self.dat, a)
            # In a zero area the recipe has nothing to align, so its address can be another variable's
            # (0x82A2DE10: the Asian discs closed when a pursuit started).
            if v is not None:
                o = (a & ~3) - BASE
                if not any(self.ed[max(o - 16, 0):o + 20]):
                    self.a_ceros.add((a, v))
        if v is None:
            v = self._buscar(self.propios, a)
        if v is None and self.zona_datos is not None:
            v = self.dato_propio(a)
        return v

    def dato_propio(self, a):
        """Data only the edition has: the run of unpaired words that contains it, to the data area."""
        a4 = a & ~3
        if self._buscar(self.dat, a4) is not None:
            return None
        ini = a4
        while ini - 4 >= BASE and self._buscar(self.dat, ini - 4) is None and a4 - ini < 0x1000:
            ini -= 4
        fin = a4 + 4
        while self._buscar(self.dat, fin) is None and fin - a4 < 0x1000:
            fin += 4
        nueva = self.zona_datos
        self.zona_datos += (fin - ini + 15) & ~15
        self.propios.append((ini, fin, nueva))
        self.propios.sort()
        return nueva + (a - ini)


def tablas_internas(w, ao, n):
    """The data words of the jump tables inside the function (after a bctr, addresses of the function)."""
    marcas = set()
    for i in range(n):
        if w[i] == 0x4E800420:  # bctr
            j = i + 1
            while j < n and ao <= w[j] < ao + 4 * n:
                marcas.add(j)
                j += 1
    return marcas


def reubicar(ed_img, ao, n, nueva, mapa, trasplantes=True):
    """The words of the edition's function (ao, n) relocated at `nueva`, and the warnings."""
    w = palabras(ed_img, ao, n)
    out = list(w)
    avisos = []
    tablas = tablas_internas(w, ao, n)
    for i in tablas:
        out[i] = nueva + (w[i] - ao)
    # jumps
    for i in range(n):
        if i in tablas:
            continue
        op = w[i] >> 26
        if op == 18 and not w[i] & 2:
            li = w[i] & 0x03FFFFFC
            li = li - 0x04000000 if li & 0x02000000 else li
            t = ao + 4 * i + li
            if ao <= t < ao + 4 * n:
                continue
            tn = mapa.codigo(t, trasplantes)
            if tn is None:
                avisos.append(f'{ao + 4 * i:08X}: salto a {t:08X} sin pareja')
                continue
            d = tn - (nueva + 4 * i)
            if not -0x02000000 <= d < 0x02000000:
                avisos.append(f'{ao + 4 * i:08X}: salto fuera de alcance')
                continue
            out[i] = (w[i] & 0xFC000003) | (d & 0x03FFFFFC)
        elif op == 16 and not w[i] & 2:
            t = ao + 4 * i + sx16(w[i] & 0xFFFC)
            if ao <= t < ao + 4 * n:
                continue
            tn = mapa.codigo(t, trasplantes)
            d = None if tn is None else tn - (nueva + 4 * i)
            if d is None or not -0x8000 <= d < 0x8000:
                avisos.append(f'{ao + 4 * i:08X}: salto condicional externo a {t:08X} sin arreglo')
                continue
            out[i] = (w[i] & 0xFFFF0003) | (d & 0xFFFC)
    # lis + use addresses
    usos = usos_lis(w, tablas)
    for il, lista in usos.items():
        alto = (w[il] & 0xFFFF) << 16
        nuevos_altos = set()
        nuevos = []
        for i, tipo in lista:
            lo = w[i] & (0xFFFC if tipo == 'ds' else 0xFFFF)
            a = (alto | lo) if tipo == 'ori' else (alto + sx16(lo)) & 0xFFFFFFFF
            if not BASE <= a < BASE + 0xD00000:
                nuevos.append((i, tipo, None))
                continue
            # a function pointer goes to the Spanish one (its hook chooses the edition's): the transplants' area is not
            # in the table of indirect calls; only the function's own jump tables point at the copy
            an = nueva + (a - ao) if ao <= a < ao + 4 * n else mapa.dir(a, False)
            if an is None:
                avisos.append(f'{ao + 4 * i:08X}: address {a:08X} without a pair in the Spanish one')
                nuevos.append((i, tipo, None))
                continue
            ha = (an >> 16) if tipo == 'ori' else ((an + 0x8000) >> 16) & 0xFFFF
            nuevos_altos.add(ha)
            nuevos.append((i, tipo, an))
        if not any(an is not None for _, _, an in nuevos):
            continue
        if len(nuevos_altos) != 1:
            avisos.append(f'{ao + 4 * il:08X}: the uses of this lis need different high halves {sorted(nuevos_altos)}')
            continue
        ha = nuevos_altos.pop()
        if any(an is None for _, _, an in nuevos):
            avisos.append(f'{ao + 4 * il:08X}: lis with uses outside and inside the image at once')
        out[il] = (w[il] & 0xFFFF0000) | ha
        for i, tipo, an in nuevos:
            if an is None:
                continue
            if tipo == 'ori':
                lo = an & 0xFFFF
            elif tipo == 'ds':
                lo = (an - (ha << 16)) & 0xFFFF
                if lo & 3:
                    avisos.append(f'{ao + 4 * i:08X}: ld/std with a displacement not a multiple of 4')
                lo = (lo & 0xFFFC) | (w[i] & 3)
            else:
                lo = (an - (ha << 16)) & 0xFFFF
            out[i] = (w[i] & 0xFFFF0000) | lo
    return out, avisos


def comprobar(esp_img, ae, ne, ed_img, ao, n, reub, nueva):
    """Instructions paired with the Spanish one that do not come out equal (internal jumps not counted)."""
    ws = palabras(esp_img, ae, ne)
    we = palabras(ed_img, ao, n)
    a = normalizar(np.array(ws, dtype=np.uint32)).tolist()
    b = normalizar(np.array(we, dtype=np.uint32)).tolist()
    malas = []
    for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(None, a, b, autojunk=False).get_opcodes():
        if tag != 'equal':
            continue
        for k in range(i2 - i1):
            s, o = ws[i1 + k], reub[j1 + k]
            op = s >> 26
            if op in (16, 18):
                # jumps: the absolute target has to be the same (or both internal)
                def destino(x, dir_):
                    if x >> 26 == 18:
                        li = x & 0x03FFFFFC
                        li = li - 0x04000000 if li & 0x02000000 else li
                        return dir_ + li
                    return dir_ + sx16(x & 0xFFFC)
                ts, to = destino(s, ae + 4 * (i1 + k)), destino(o, nueva + 4 * (j1 + k))
                if ae <= ts < ae + 4 * ne and nueva <= to < nueva + 4 * n:
                    continue
                if ts != to:
                    malas.append((ae + 4 * (i1 + k), s, o))
            elif op == 15 and (s >> 16) & 31 == 0 and 0x8200 <= (s & 0xFFFF) <= 0x82D0 and s != o:
                malas.append((ae + 4 * (i1 + k), s, o))  # the high half of an address
    return malas


def emparejar_grupo(esp, img, fes, fos):
    """The functions of a different stretch: N against N one to one; if not, each with the most similar Spanish one (normalised
    instructions, similarity >= 0.6), without repeating. Those left without a pair have no hook."""
    if len(fes) == len(fos):
        return {ao: fe_ for (ao, _), fe_ in zip(fos, fes)}
    def norm(im, a, n):
        return normalizar(np.array(palabras(im, a, n), dtype=np.uint32)).tolist()
    ne = [norm(esp, a, n) for a, n in fes]
    cand = []
    for ao, n in fos:
        no = norm(img, ao, n)
        for k, x in enumerate(ne):
            cand.append((difflib.SequenceMatcher(None, x, no, autojunk=False).ratio(), ao, k))
    cand.sort(reverse=True)
    pares, usadas = {}, set()
    for parecido, ao, k in cand:
        if parecido < 0.6 or ao in pares or k in usadas:
            continue
        pares[ao] = fes[k]
        usadas.add(k)
    return pares


def vuelta_en(esp, img, ae, ne, ao, n, nueva, v):
    """The return address of the transplanted function that corresponds to the Spanish `v` (that of the bl at v - 4)."""
    a = normalizar(np.array(palabras(esp, ae, ne), dtype=np.uint32)).tolist()
    b = normalizar(np.array(palabras(img, ao, n), dtype=np.uint32)).tolist()
    k = (v - 4 - ae) // 4
    for bs, be, m in difflib.SequenceMatcher(None, a, b, autojunk=False).get_matching_blocks():
        if bs <= k < bs + m:
            return nueva + 4 * (be + k - bs) + 4
    return None


def trasplantar(ed, base, verbose=True, a_espanola=None, vueltas=()):
    """The edition's functions to transplant, relocated from `base`: (code, functions, data, end, returns).
    a_espanola: {edition function: Spanish function} that are not transplanted (the calls go to the Spanish one, with its
    hooks). vueltas: Spanish return addresses some hook looks at; those of the transplanted ones are given."""
    a_espanola = a_espanola or {}
    esp = open('pal_es/imagen.bin', 'rb').read()
    img = open(ed + '/imagen.bin', 'rb').read()
    fe, fo, tramos = alinear(esp, img)
    copias = r.generar(esp, img)[0]
    mapa = Mapa(fe, fo, tramos, copias, esp, img)
    for ao_, ae_ in a_espanola.items():
        n_ = dict(fo)[ao_]
        mapa.cod.append((ao_, ao_ + 4 * n_, ae_))
    mapa.cod.sort()
    candidatas = []
    for tag, i1, i2, j1, j2 in tramos:
        if tag == 'equal':
            continue
        pares = emparejar_grupo(esp, img, fe[i1:i2], fo[j1:j2])
        for k in range(j1, j2):
            ao, n = fo[k]
            par = pares.get(ao)
            if ao in a_espanola:
                continue
            candidatas.append((ao, n, par[0] if par else 0, par[1] if par else 0, tag))
    # the noise filter: relocated over its Spanish address, without transplants, equal to the Spanish one
    lista = []
    for ao, n, ae, ne, tag in candidatas:
        if ae and n == ne:
            reub, avisos = reubicar(img, ao, n, ae, mapa, trasplantes=False)
            if reub == palabras(esp, ae, ne):
                if verbose:
                    print(f'  equal after relocation: {ao:08X}({n}) = {ae:08X}')
                continue
        lista.append((ao, n, ae, ne, tag))
    dir_ = base
    for ao, n, ae, ne, tag in lista:
        mapa.tras.append((ao, ao + 4 * n, dir_))
        dir_ += (4 * n + 15) & ~15
    mapa.tras.sort()
    mapa.zona_datos = dir_
    codigo = bytearray()
    funciones = []
    for ao, n, ae, ne, tag in lista:
        nueva = mapa.codigo(ao)
        reub, avisos = reubicar(img, ao, n, nueva, mapa)
        malas = comprobar(esp, ae, ne, img, ao, n, reub, nueva) if ae else []
        if verbose:
            print(f'{tag:8s} {ed} {ao:08X}({n}) -> {nueva:08X}; Spanish {ae:08X}({ne}); {len(avisos)} warnings, '
                  f'{len(malas)} emparejadas distintas')
            for a in avisos[:8]:
                print('    warning:', a)
            for a, s_, o in malas[:8]:
                print(f'    different: {a:08X} es {s_:08X} relocated {o:08X}')
        codigo += b''.join(struct.pack('>I', x) for x in reub)
        codigo += bytes((-len(codigo)) % 16)
        funciones.append({'origen': ao, 'palabras': n, 'nueva': nueva, 'espanola': ae, 'tipo': tag,
                          'avisos': avisos})
    datos = [{'nueva': nv, 'origen': o, 'bytes': f - o} for o, f, nv in mapa.propios]
    if verbose:
        for d in datos:
            print(f'  own data {d["origen"]:08X}+{d["bytes"]:X} -> {d["nueva"]:08X}')
        for a, v in sorted(mapa.a_ceros):
            print(f'  UNRELIABLE: {a:08X} -> {v:08X}, zero memory resolved by the recipe alone')
        print(f'{len(lista)} functions to transplant, {len(codigo)} bytes of code; {len(datos)} own data')
    vueltas_nuevas = []
    for v in vueltas:
        for f in funciones:
            if f['espanola'] and f['espanola'] <= v < f['espanola'] + 4 * dict(fe)[f['espanola']]:
                vn = vuelta_en(esp, img, f['espanola'], dict(fe)[f['espanola']], f['origen'], f['palabras'],
                               f['nueva'], v)
                if verbose:
                    print(f'  return {v:08X} -> {vn:08X}' if vn else f'  return {v:08X}: NO EQUIVALENT')
                if vn:
                    vueltas_nuevas.append((v, vn))
    return codigo, funciones, datos, mapa.zona_datos, vueltas_nuevas


def main():
    trasplantar(sys.argv[1], 0x82CA1000)


if __name__ == '__main__':
    main()
