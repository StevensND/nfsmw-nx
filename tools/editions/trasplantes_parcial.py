# -*- coding: utf-8 -*-
# app/assets/trasplantes.bin with only some of the editions (docs/editions.md), for a build made without the executables
# of all of them. The repository's trasplantes.toml, .inc and addresses stay as they are: each edition given is relocated
# to the place it has in app/trasplantes.toml, and the functions of the others are only a return (blr).
# The NRO must not be used with the discs of the editions left out: their own functions do nothing in it.
# Usage: trasplantes_parcial.py <app folder> <edition folder>...   (usa, rus, jpn, kor, cht)
# Run it in the folder with <edition>/imagen.bin and pal_es/imagen.bin, as trasplantes_todos.py.
import os, re, struct, sys
from trasplante import trasplantar
from trasplantes_todos import BASE, EDICIONES, VUELTAS

BLR = 0x4E800020


def main():
    app, pedidas = sys.argv[1], sys.argv[2:]
    conocidas = {carpeta: (nombre, a_espanola) for nombre, carpeta, a_espanola in EDICIONES}
    if not pedidas or any(c not in conocidas for c in pedidas):
        sys.exit(f'usage: trasplantes_parcial.py <app folder> <edition>...  (of {", ".join(conocidas)})')
    toml = open(os.path.join(app, 'trasplantes.toml'), encoding='utf-8').read()
    tabla = [(int(d, 16), int(t, 16), int(o, 16)) for d, t, o in
             re.findall(r'^0x([0-9A-F]+) = \{ size = 0x([0-9A-F]+) \}  # .*? ([0-9A-F]{8}), PAL Spanish', toml, re.M)]
    if not tabla or len(tabla) != len(re.findall(r'^0x', toml, re.M)):
        sys.exit('trasplantes_parcial: app/trasplantes.toml is not as trasplantes_todos.py writes it')
    nombres = dict(re.findall(r'^0x([0-9A-F]+) = .*?  # (.*?) [0-9A-F]{8}, PAL Spanish', toml, re.M))
    zona = bytearray(max(d + t for d, t, _ in tabla) - BASE)
    for d, t, _ in tabla:
        zona[d - BASE:d - BASE + t] = struct.pack('>I', BLR) * (t // 4)
    for carpeta in pedidas:
        nombre, a_espanola = conocidas[carpeta]
        # trasplantes.toml has 'PAL English' where trasplantes_todos.py says 'PAL ingles', and so on: by the order
        orden = list(dict.fromkeys(nombres.values()))
        if len(orden) != len(EDICIONES):
            sys.exit('trasplantes_parcial: app/trasplantes.toml does not have every edition')
        del_toml = orden[[c for _, c, _ in EDICIONES].index(carpeta)]
        suyas = [x for x in tabla if nombres[f'{x[0]:08X}'] == del_toml]
        codigo, funciones, _, _, _ = trasplantar(carpeta, suyas[0][0], verbose=False, a_espanola=a_espanola,
                                                 vueltas=VUELTAS)
        if [(f['nueva'], 4 * f['palabras'], f['origen']) for f in funciones] != suyas:
            sys.exit(f'trasplantes_parcial: the functions of {carpeta} are not those of app/trasplantes.toml')
        for f in funciones:
            i, n = f['nueva'] - suyas[0][0], 4 * f['palabras']
            zona[f['nueva'] - BASE:f['nueva'] - BASE + n] = codigo[i:i + n]
        print(f'{del_toml}: {len(funciones)} functions, the same as in app/trasplantes.toml')
    os.makedirs(os.path.join(app, 'assets'), exist_ok=True)
    open(os.path.join(app, 'assets', 'trasplantes.bin'), 'wb').write(zona)


if __name__ == '__main__':
    main()
