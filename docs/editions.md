# Editions and languages

**One NRO runs every edition of the game.** It has the translated code of the PAL Spanish edition and reads everything
else from the player's own `default.xex`. In version 1.0.0 each edition had its own NRO.

## Why it is possible

The editions are separate compilations of almost the same source code. Compared with PAL Spanish:

| Edition | Its code | Its data |
|---|---|---|
| PAL French, German, Italian | The same; five instructions that load the language number | The same, except the region strings |
| PAL English (and the Russian and Polish fan translations made on it) | The same, at other addresses | The same; the pointers move |
| USA | Three functions changed and one new (language and region) | The same; the pointers move |
| Japan | About 20 functions changed or new | About 36 KB of its own |
| Korea, Asia (Traditional Chinese) | Four and eight new functions | The same 36 KB |

## What the NRO does when it starts

`app/src/nfsmw/nfsmw_ediciones.cpp` does all of it, after the executable is loaded and before the game runs:

1. **Recognises the edition** by a fingerprint of the executable's section table.
2. **Moves its data to the PAL Spanish layout** with that edition's *recipe*: a list of stretches to copy and pointers
   to correct. The recipes are in `nfsmw_ediciones_recetas.inc`.
3. **Applies what each edition does differently**: its language and country codes, and the functions only it has
   (*transplants*). The generator translates those functions too, at free addresses, and a hook in the Spanish function
   calls the one of the running edition.

## Choosing another language

Most discs hold the texts of several languages (`LANGUAGES\<NAME>.BIN`, inside the `ZZDATA` files), and the executable
picks one. The menu's **Language** setting changes it, for English, French, German, Italian and Spanish, when
`NFS/ZDIR.BIN`, the index of those files, lists its texts. With **System**, the game stays in the disc's language. The
voices are always the disc's, and so are the movies when the disc has none in the chosen language.

`nfsmw_idioma` in `nfsmw.toml` forces a language by its number, without that check.

## Fan translations

A fan translation that changes the game's *code* loses that change, because the NRO does not run the code of
`default.xex`. The Polish one changes a single branch, which shows the subtitles, and the port does it by itself.

## The tools

They are in `tools/editions` and read the decompressed image of each executable (`<edition>/imagen.bin`), never
published. `test/save_image.mjs` of the [installer's repository](https://github.com/StevensND/nfsmw-nx-installer) saves
it from an ISO.

| Tool | What it does |
|---|---|
| `medir_datos.py` ("measure data") | Aligns the data of two editions and counts what is different |
| `comparar_funciones.py` ("compare functions") | Lists the functions an edition has that PAL Spanish does not |
| `receta.py` ("recipe") | Makes an edition's recipe, and checks it: applied to its image, the data have to come out as the Spanish ones except what is the edition's own |
| `recetas_cpp.py` | Writes all the recipes in the `.inc` the NRO is built with |
| `trasplante.py`, `trasplantes_todos.py` ("transplant", "all transplants") | Relocate the editions' own functions to a free area and write `app/assets/trasplantes.bin`, `app/trasplantes.toml` and the hooks |
| `emparejar.py`, `datos_por_referencias.py`, `direcciones.py`, `verificar_*.py` | Find where an address of one edition is in another |

## The installer's list

The installer page identifies the edition by the SHA-256 of `default.xex` and, if it does not know it, by the
fingerprint of the decompressed image, in `release/manifest.json` of its repository. All the entries name the same NRO.
