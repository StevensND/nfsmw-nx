# -*- coding: utf-8 -*-
# One NRO for every edition (docs/editions.md): writes receta.py's recipes, with what each edition does differently (default
# language and ISO codes), in an .inc for the NRO (app/src/nfsmw/nfsmw_ediciones_recetas.inc, read by nfsmw_ediciones.cpp).
#
# Each edition is recognised by the fingerprint of its layout: 64-bit FNV-1a of the first 16 bytes (name, size and address)
# of each section header of the loaded image's PE. Those that share their layout with the Spanish one (French, German,
# Italian) need no recipe: only their language, read from their li r3,N.
#
# Usage: recetas_cpp.py <output.inc>
import struct, sys

import receta as r

EDICIONES = [
    # name, folder, address of its SetDefaultLanguage (the li r3,N; from emparejar.py), console rule
    # (XGetLanguage's language, the game's language if it matches; if not, the li's or 0), ISO codes (language, country) or None
    # if it uses the Spanish table (0x823AF018 / 0x823AF0F8)
    ('PAL ingles', 'rus', 0x822BCD20, None, None),
    ('USA', 'usa', 0x822BCD08, None, ('EN', 'US')),
    ('Japonesa', 'jpn', 0x822BCB68, None, ('ja', 'JP')),
    ('Coreana', 'kor', 0, (7, 8), ('ko', 'KP')),
    ('China tradicional', 'cht', 0, (8, 9), ('en', '??')),
]


def huella(img):
    pe = struct.unpack_from('<I', img, 0x3c)[0]
    n = struct.unpack_from('<H', img, pe + 6)[0]
    opt = struct.unpack_from('<H', img, pe + 20)[0]
    s = pe + 24 + opt
    h = 0xcbf29ce484222325
    for i in range(n):
        for byte in img[s + 40 * i:s + 40 * i + 16]:
            h = ((h ^ byte) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


# The code's fingerprint: 64-bit FNV-1a of the whole .text section (virtual address and size). If the player's default.xex
# gives none of the known ones, it has a code patch (a fan translation) the NRO does not run: its
# code is the one translated from the Spanish edition. The log says so.
CODIGOS = [
    ('PAL espanol', 'pal_es'), ('PAL frances', 'pal_fr'), ('PAL aleman', 'pal_de'), ('PAL italiano', 'pal_it'),
    ('PAL ingles', 'rus'), ('Polaca (fans, subtitulos siempre)', 'pal_pl'), ('USA', 'usa'), ('Japonesa', 'jpn'),
    ('Coreana', 'kor'), ('China tradicional', 'cht'),
]


def huella_codigo(img):
    pe = struct.unpack_from('<I', img, 0x3c)[0]
    n = struct.unpack_from('<H', img, pe + 6)[0]
    opt = struct.unpack_from('<H', img, pe + 20)[0]
    s = pe + 24 + opt
    for i in range(n):
        if img[s + 40 * i:s + 40 * i + 8].rstrip(b'\0') == b'.text':
            tam, dir_ = struct.unpack_from('<II', img, s + 40 * i + 8)
            h = 0xcbf29ce484222325
            for byte in img[dir_:dir_ + tam]:
                h = ((h ^ byte) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
            return h
    return 0


def punto_de_entrada(img):
    pe = struct.unpack_from('<I', img, 0x3c)[0]
    return r.BASE + struct.unpack_from('<I', img, pe + 24 + 16)[0]


def main():
    esp = open('pal_es/imagen.bin', 'rb').read()
    tls_esp = r.secciones_por_nombre(esp)['.tls'][0]
    out = ['// Made by tools/editions/recetas_cpp.py: the recipes of the single NRO (docs/editions.md).',
           '// Positions, lengths, addends and addresses and, where the edition has nothing to put (the words without a',
           '// source), the Spanish value: some tens of constants and short codes an edition. Do not edit by hand.',
           '',
           f'constexpr uint64_t kHuellaEspanol = 0x{huella(esp):016X}ull;',
           f'constexpr uint32_t kEntradaEspanol = 0x{punto_de_entrada(esp):08X};',
           f'constexpr uint32_t kTlsEspanol = 0x{tls_esp:08X};',
           '']
    tabla = []
    for k, (nombre, carpeta, dir_idioma, consola, iso) in enumerate(EDICIONES):
        ed = open(f'{carpeta}/imagen.bin', 'rb').read()
        copias, puntos, absolutas, sin_origen, propias = r.generar(esp, ed)
        tls_ed = r.secciones_por_nombre(ed)['.tls'][0]
        out.append(f'// {nombre} ({carpeta}): {len(copias)} copias, {len(puntos)} punteros, {len(absolutas)} absolutas; '
                   f'{len(sin_origen)} Spanish words without a source, {len(propias)} of the edition\'s own')
        out.append(f'constexpr Copia kCopias{k}[] = {{' + ', '.join(f'{{0x{d:08X}, 0x{o:08X}, {n}}}' for d, o, n in copias) + '};')
        out.append(f'constexpr Punto kPuntos{k}[] = {{' + ', '.join(f'{{0x{d:08X}, 0x{s:08X}}}' for d, s in puntos) + '};')
        if absolutas:
            out.append(f'constexpr Punto kAbsolutas{k}[] = {{' + ', '.join(f'{{0x{d:08X}, 0x{v:08X}}}' for d, v in absolutas) + '};')
        abs_ref = f'kAbsolutas{k}, {len(absolutas)}' if absolutas else 'nullptr, 0'
        con = f'{consola[0]}, {consola[1]}' if consola else '-1, -1'
        iso_ref = f'"{iso[0]}", "{iso[1]}"' if iso else 'nullptr, nullptr'
        tabla.append(f'    {{"{nombre}", 0x{huella(ed):016X}ull, 0x{tls_ed:08X}, kCopias{k}, {len(copias)}, kPuntos{k}, '
                     f'{len(puntos)}, {abs_ref}, 0x{dir_idioma:08X}, {con}, {iso_ref}}},')
        out.append('')
    out.append('constexpr Receta kRecetas[] = {')
    out.extend(tabla)
    out.append('};')
    out.append('')
    out.append('// Fingerprints of the known editions\' code (.text) (huella_codigo).')
    out.append('constexpr Codigo kCodigos[] = {')
    for nombre, carpeta in CODIGOS:
        out.append(f'    {{"{nombre}", 0x{huella_codigo(open(carpeta + "/imagen.bin", "rb").read()):016X}ull}},')
    out.append('};')
    open(sys.argv[1], 'w', encoding='utf-8', newline='\n').write('\n'.join(out) + '\n')
    print('written', sys.argv[1])
    for nombre, carpeta, *_ in EDICIONES:
        print(f'  {nombre}: fingerprint 0x{huella(open(carpeta + "/imagen.bin", "rb").read()):016X}')
    for c in ('pal_fr', 'pal_de', 'pal_it', 'pal_pl'):
        h = huella(open(c + '/imagen.bin', 'rb').read())
        print(f'  {c}: fingerprint 0x{h:016X}' + (' = Spanish' if h == huella(esp) else ''))


if __name__ == '__main__':
    main()
