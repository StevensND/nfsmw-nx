# -*- coding: utf-8 -*-
# One NRO for every edition (docs/editions.md): gathers each edition's own code (trasplante.py) in a free area of the
# image, after .XBLD (0x82CA1000-0x82CD0000), and writes:
#   <app>/assets/trasplantes.bin        the relocated code, only for the generator (assets does not go to the repository: it
#                                       is game code); the data gaps are zero
#   <app>/trasplantes.toml              [[extra_code]] and a [functions] entry for each transplanted function
#   <app>/src/nfsmw/nfsmw_trasplantes_datos.inc  the data only the edition has, which the NRO copies from the player's
#                                       default.xex when it loads it
#   <app>/src/nfsmw/nfsmw_trasplantes.inc  the hooks: the Spanish function calls the edition's
# Usage: trasplantes_todos.py <app folder>
import os, sys
from trasplante import trasplantar

BASE = 0x82CA1000
FIN = 0x82CD0000
# the recipe's name (recetas_cpp.py, kRecetas of nfsmw_ediciones_recetas.inc), its folder
# and the edition's functions that are not transplanted, with the Spanish one their calls go to: the SetDefaultLanguage of
# the Korean and the Chinese ones (they choose the language by the console's) go to the Spanish one, which has the language hook
# (nfsmw_ediciones.cpp: the edition's, or nfsmw_idioma); and so does their default language (to the Spanish 0x8245FD70)
EDICIONES = [('PAL ingles', 'rus', {}), ('USA', 'usa', {}), ('Japonesa', 'jpn', {}),
             ('Coreana', 'kor', {0x822BCDA8: 0x822BCD10, 0x8245FF38: 0x8245FD70}),
             ('China tradicional', 'cht', {0x822BCFC8: 0x822BCD10, 0x82460158: 0x8245FD70})]
# Return addresses the hooks of nfsmw_ediciones.cpp look at: the start-up call to SetLanguage
VUELTAS = [0x823B4A40]


def main():
    app = sys.argv[1]
    zona = bytearray()
    funciones, datos = [], []
    dir_ = BASE
    vueltas = []
    for nombre, carpeta, a_espanola in EDICIONES:
        print(f'== {nombre} ({carpeta}) from {dir_:08X}')
        codigo, fs, ds, fin, vs = trasplantar(carpeta, dir_, a_espanola=a_espanola, vueltas=VUELTAS)
        vueltas += [(nombre, v, vn) for v, vn in vs]
        zona += bytes(dir_ - BASE - len(zona)) + codigo
        funciones += [dict(f, edicion=nombre) for f in fs]
        datos += [dict(d, edicion=nombre) for d in ds]
        dir_ = (fin + 0xFF) & ~0xFF
    assert dir_ <= FIN, f'the area overflows: {dir_:08X}'
    zona += bytes(dir_ - BASE - len(zona))
    os.makedirs(os.path.join(app, 'assets'), exist_ok=True)
    open(os.path.join(app, 'assets', 'trasplantes.bin'), 'wb').write(zona)

    t = ['# Made by tools/editions/trasplantes_todos.py: the code of the other editions that the PAL Spanish one does not have,',
         '# relocated to its layout (docs/editions.md). assets/trasplantes.bin comes from the discs and is not published.',
         '',
         '[[extra_code]]',
         f'address = 0x{BASE:08X}',
         'file = "assets/trasplantes.bin"',
         '',
         '[functions]']
    for f in funciones:
        t.append(f'0x{f["nueva"]:08X} = {{ size = 0x{4 * f["palabras"]:X} }}  # {f["edicion"]} {f["origen"]:08X}, '
                 f'PAL Spanish {f["espanola"]:08X}')
    open(os.path.join(app, 'trasplantes.toml'), 'w', encoding='utf-8', newline='\n').write('\n'.join(t) + '\n')

    variantes = {n: k + 1 for k, (n, _) in enumerate(
        [('PAL ingles', ''), ('USA', ''), ('Japonesa', ''), ('Coreana', ''), ('China tradicional', '')])}
    c = ["// The other editions' own code (docs/editions.md): the data only the edition has. nfsmw_ediciones.cpp includes it.",
         "// Generated: do not edit by hand. Variant: 1 + the recipe's position in kRecetas (0 = the Spanish layout, without",
         '// transplants).',
         '',
         'constexpr DatoPropio kDatosPropios[] = {']
    for d in datos:
        c.append(f'    {{{variantes[d["edicion"]]}, 0x{d["nueva"]:08X}, 0x{d["origen"]:08X}, 0x{d["bytes"]:X}}},'
                 f'  // {d["edicion"]}')
    if not datos:
        c.append('    {0, 0, 0, 0},')
    c += ['};', '', '// The return addresses of the transplanted functions that match those the hooks look at.',
          'constexpr Vuelta kVueltas[] = {']
    for nombre, v, vn in vueltas:
        c.append(f'    {{{variantes[nombre]}, 0x{v:08X}, 0x{vn:08X}}},  // {nombre}')
    if not vueltas:
        c.append('    {0, 0, 0},')
    c += ['};']
    open(os.path.join(app, 'src', 'nfsmw', 'nfsmw_trasplantes_datos.inc'), 'w', encoding='utf-8',
         newline='\n').write('\n'.join(c) + '\n')
    c = ["// The other editions' own code (docs/editions.md): the Spanish function calls the edition's. nfsmw_ediciones.cpp",
         '// includes it at the end. Generated: do not edit by hand.',
         '']
    por_espanola = {}
    for f in funciones:
        if f['espanola']:
            por_espanola.setdefault(f['espanola'], []).append(f)
    for es in sorted(por_espanola):
        c.append(f'REX_EXTERN(__imp__sub_{es:08X});')
        for f in por_espanola[es]:
            c.append(f'REX_EXTERN(sub_{f["nueva"]:08X});')
    c.append('')
    for es in sorted(por_espanola):
        nombres = ', '.join(f'{f["edicion"]} {f["origen"]:08X}' for f in por_espanola[es])
        c.append(f'// {nombres}')
        c.append(f'REX_HOOK_RAW(sub_{es:08X}) {{')
        c.append('  switch (nfsmw::ediciones::Variante()) {')
        for f in por_espanola[es]:
            c.append(f'    case {variantes[f["edicion"]]}:')
            c.append(f'      nfsmw::ediciones::Visto(0x{es:08X}, 0x{f["nueva"]:08X});')
            c.append(f'      sub_{f["nueva"]:08X}(ctx, base);')
            c.append('      return;')
        c.append('  }')
        c.append(f'  __imp__sub_{es:08X}(ctx, base);')
        c.append('}')
        c.append('')
    sin = [f for f in funciones if not f['espanola']]
    if sin:
        c.append('// Without a Spanish function (only other transplanted ones call them): ' +
                 ', '.join(f'{f["edicion"]} {f["origen"]:08X} -> {f["nueva"]:08X}' for f in sin))
    open(os.path.join(app, 'src', 'nfsmw', 'nfsmw_trasplantes.inc'), 'w', encoding='utf-8',
         newline='\n').write('\n'.join(c) + '\n')
    print(f'written: {len(funciones)} functions, {len(datos)} own data, area {BASE:08X}-{dir_:08X}')


if __name__ == '__main__':
    main()
