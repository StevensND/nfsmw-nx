//nfsmw - one NRO for every edition of the game (docs/editions.md).
//
// The NRO carries the code of the Spanish PAL edition and reads the data of each player's default.xex. The other
// editions are twin builds with the code shifted: their data are the same as the Spanish one's, at other addresses.
// Here, with the SDK's converter (port 622, UserModule::SetXexConverter, between the load of the xex and the rest of
// its setup), another edition's image is rewritten in the Spanish layout with that edition's recipe
// (nfsmw_ediciones_recetas.inc: ranges to copy, additions to pointers and addresses, and the Spanish value of the few
// words the edition does not have), and its header with the Spanish entry point and TLS address. Those that share the
// Spanish layout (French, German, Italian) do not change.
//
// What each edition does differently, with hooks:
//  - the default language: the li r3,N of its SetDefaultLanguage (Spanish 4, French 1, German 2, Italian 3, English and
//    USA 0, Japanese 10; the Korean and Chinese ones choose 8 / 9 by the console's language). The NRO's code has the
//    Spanish 4 in SetDefaultLanguage (sub_822BCD10), at the start (sub_823B4A38: li r3,4 and bl SetLanguage, return
//    0x823B4A40) and in sub_8245FD70;
//  - the ISO codes of the language and the country (sub_823AF018 and sub_823AF0F8 in the Spanish one, a table by
//    language): USA, Japanese, Korean and Chinese return a fixed one ("EN"/"US", "ja"/"JP", "ko"/"KP", "en"/"??"). They
//    are written in the places of "en" and "GB" of the converted image's Spanish table (the edition does not have that
//    table: they are free).
//  - the code patches of fan translations, which the NRO does not run: the Polish one's (subtitles always) has its hook;
//    any other is reported in the log by the code's fingerprint (kCodigos).
// nfsmw_idioma forces a language (if the disc's data have it).
// The menu's Language row (the key `language`) also sets the game's (ElegirIdioma): the PAL discs carry the texts of
// several languages and the executable picks one. "System" is the disc's.

#include <rex/cvar.h>
#include <rex/filesystem/entry.h>
#include <rex/filesystem/file.h>
#include <rex/filesystem/vfs.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/system/user_module.h>
#include <rex/system/util/xex2_info.h>
#include <rex/system/xex_module.h>

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

REXCVAR_DEFINE_BOOL(nfsmw_ediciones, true, "NFSMW",
                    "16/12/2026: un solo NRO para todas las ediciones: el default.xex de otra edicion se recoloca en la "
                    "disposicion del PAL espanol al cargarlo, y se aplica su idioma. false = solo el espanol, como antes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nfsmw_idioma, -1, "NFSMW",
                     "Idioma del juego: -1 = el de la edicion del disco; 0 ingles, 1 frances, 2 aleman, 3 italiano, 4 "
                     "espanol, 5 neerlandes, 6 sueco, 7 danes, 8 coreano, 9 chino tradicional, 10 japones, 12 polaco, 13 "
                     "finlandes (solo si los datos del disco lo traen)")
    .range(-1, 13)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_822BCBD0);
REX_EXTERN(__imp__sub_82282E98);
REX_EXTERN(__imp__sub_823AF018);
REX_EXTERN(__imp__sub_823AF0F8);
REX_EXTERN(__imp__sub_822874E0);
REX_EXTERN(__imp__sub_82287B78);
REX_EXTERN(__imp__sub_82287558);

namespace nfsmw::ediciones {
namespace {

struct Copia {
  uint32_t destino, origen, palabras;
};
struct Punto {
  uint32_t destino, valor;  // addition (dots) or value (absolute)
};
struct Receta {
  const char* nombre;
  uint64_t huella;
  uint32_t tls;  // the edition's .tls address
  const Copia* copias;
  uint32_t n_copias;
  const Punto* puntos;
  uint32_t n_puntos;
  const Punto* absolutas;
  uint32_t n_absolutas;
  uint32_t dir_idioma;  // its SetDefaultLanguage (li r3,N); 0 = by the console
  int consola_idioma, consola_valor;
  const char* iso_idioma;
  const char* iso_pais;
};
struct Codigo {
  const char* nombre;
  uint64_t huella;
};
struct DatoPropio {
  int variante;
  uint32_t nueva, origen, bytes;  // in the area of the transplants; in the edition's image
};
struct Vuelta {
  int variante;
  uint32_t espanola, nueva;  // a return address a hook looks at, and that of the transplanted function
};

#include "nfsmw_ediciones_recetas.inc"
#include "nfsmw_trasplantes_datos.inc"

constexpr uint32_t kBase = 0x82000000;
constexpr uint32_t kSetDefaultLanguage = 0x822BCD10;  // li r3,4; b SetLanguage (in the Spanish one)
constexpr uint32_t kVueltaArranque = 0x823B4A40;       // sub_823B4A38: li r3,4; bl SetLanguage
constexpr uint32_t kSitioIsoIdioma = 0x82086EE8;       // "en" of the Spanish table
constexpr uint32_t kSitioIsoPais = 0x82086F44;         // «GB»

// The load of the cutscene subtitles (sub_822874E0: a beq that skips sub_82287558 if the language is 0 and the object
// does not ask for them). The Polish fan translation, over the English PAL (language 0), removes that beq (nop at
// 0x8228753C of its layout; 0x8228752C in the Spanish one) to always load its subtitles.
constexpr uint32_t kSaltoSubtitulosIngles = 0x8228753C;
constexpr uint32_t kSaltoSubtitulosEspanol = 0x8228752C;
constexpr uint32_t kNop = 0x60000000;

// The language table (id, name, LANGUAGES\\<name>.BIN, its fonts, its separators). The Spanish one has 10 rows and
// the Asian one 13: it lacks Korean, Chinese and Japanese, and their discs, without nfsmw_idioma, asked for
// memcard\\LOCALE_UNKNOWN.loc and closed. Its loops stop at row 10, so the three go in the rows of languages no
// edition chooses (Dutch, Swedish and Danish). The texts and the fonts, at the end of the transplants' area (which is
// zero there), with the values of the Asian table.
constexpr uint32_t kTablaIdiomas = 0x828FF000;
constexpr uint32_t kFuentesIngles = 0x828FEF70, kBytesFuentes = 0x6C;
constexpr uint32_t kSeparadoresIngles = 0x828FEF24;  // ".,\\x03": the Asian recipe leaves FFFFFFFF in its place
constexpr uint32_t kSeparadores = 0x2E2C0300;
constexpr uint32_t kSitioIdiomas = 0x82CCF800, kPasoIdioma = 0xC0;
struct IdiomaAsiatico {
  uint32_t fila, id_espanol, id;
  const char *nombre, *archivo;
  struct {
    uint32_t sitio, valor;
  } fuente[2];  // what changes in its font list against the English one
};
constexpr IdiomaAsiatico kIdiomasAsiaticos[] = {
    {5, 5, 8, "KOREAN", "LANGUAGES\\KOREAN.BIN", {{0x20, 0x07B7C74A}, {0x24, 0x01424892}}},
    {6, 6, 9, "CHINESE", "LANGUAGES\\CHINESE.BIN", {{0x20, 0x07B7C74A}, {0x24, 0x01424892}}},
    {9, 7, 10, "JAPANESE", "LANGUAGES\\JAPANESE.BIN", {{0x08, 0xE0463AFA}, {0x08, 0xE0463AFA}}},
};

std::atomic<int> g_idioma{-1};  // -1: not decided (the code's, 4)
std::atomic<int> g_elegido{-1};        // the menu's Language row, if the disc has it; -1 = the disc's
std::atomic<bool> g_videos_disco{false};  // the disc has no movies in the chosen one: its own are used
std::atomic<bool> g_iso{false};
std::atomic<bool> g_subtitulos_siempre{false};
// 1 + the recipe's position in kRecetas: it chooses the edition's transplanted code (nfsmw_trasplantes.inc). 0 = the
// Spanish layout (Spanish, French, German, Italian), without transplants.
std::atomic<int> g_variante{0};
const char* g_edicion = "PAL espanol";

inline uint32_t L32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return __builtin_bswap32(v);
}
inline void E32(uint8_t* p, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}

// FNV-1a of the first 16 bytes of each PE section header (little-endian).
uint64_t Huella(const uint8_t* img, uint32_t tam) {
  if (tam < 0x400) return 0;
  uint32_t pe;
  std::memcpy(&pe, img + 0x3C, 4);
  if (pe > tam - 0x100) return 0;
  uint16_t n, opt;
  std::memcpy(&n, img + pe + 6, 2);
  std::memcpy(&opt, img + pe + 20, 2);
  const uint32_t s = pe + 24 + opt;
  if (uint64_t(s) + 40ull * n > tam) return 0;
  uint64_t h = 0xcbf29ce484222325ull;
  for (uint32_t i = 0; i < n; ++i) {
    for (uint32_t k = 0; k < 16; ++k) h = (h ^ img[s + 40 * i + k]) * 0x100000001b3ull;
  }
  return h;
}

// FNV-1a of the .text section (virtual address and size).
uint64_t HuellaCodigo(const uint8_t* img, uint32_t tam) {
  if (tam < 0x400) return 0;
  uint32_t pe;
  std::memcpy(&pe, img + 0x3C, 4);
  if (pe > tam - 0x100) return 0;
  uint16_t n, opt;
  std::memcpy(&n, img + pe + 6, 2);
  std::memcpy(&opt, img + pe + 20, 2);
  const uint32_t s = pe + 24 + opt;
  if (uint64_t(s) + 40ull * n > tam) return 0;
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t* c = img + s + 40 * i;
    if (std::memcmp(c, ".text\0\0\0", 8) != 0) continue;
    uint32_t t, d;
    std::memcpy(&t, c + 8, 4);
    std::memcpy(&d, c + 12, 4);
    if (uint64_t(d) + t > tam) return 0;
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t k = 0; k < t; ++k) h = (h ^ img[d + k]) * 0x100000001b3ull;
    return h;
  }
  return 0;
}

// Warns if the code of default.xex is not that of any known edition: a fan patch in the code, which the NRO does not
// run (its code is the translated Spanish one). Known patches have their hook here.
void ComprobarCodigo(const uint8_t* img, uint32_t tam) {
  const uint64_t h = HuellaCodigo(img, tam);
  for (const Codigo& c : kCodigos) {
    if (c.huella == h) {
      REXLOG_INFO("[ediciones] codigo: {} (huella {:016X})", c.nombre, h);
      return;
    }
  }
  REXLOG_INFO("[ediciones] el codigo del default.xex (huella {:016X}) no es el de ninguna edicion conocida: trae un "
              "parche de codigo (de fans) que este NRO no aplica; los textos y datos si se usan",
              h);
}

// The Polish translation's nop at the subtitles' beq (in the layout of the unconverted image).
bool SubtitulosSiempre(const uint8_t* img, uint32_t tam, uint32_t dir) {
  return dir - kBase + 4 <= tam && L32(img + (dir - kBase)) == kNop;
}

// An edition's language by its li r3,N (or by the console, the Korean and Chinese ones).
int IdiomaDe(const uint8_t* img, uint32_t tam, uint32_t dir, int consola_idioma, int consola_valor) {
  if (dir && dir - kBase + 4 <= tam) {
    const uint32_t w = L32(img + (dir - kBase));
    if ((w & 0xFFFF0000u) == 0x38600000u) return int(int16_t(w & 0xFFFF));
  }
  if (consola_idioma >= 0) return consola_valor;  // un disco coreano o chino: su idioma (nfsmw_idioma elige otro)
  return 0;
}

bool Aplicar(const Receta& r, const uint8_t* vieja, uint32_t tam_vieja, uint8_t* nueva, uint32_t tam_nueva) {
  std::memcpy(nueva, vieja, std::min(tam_vieja, tam_nueva));
  auto dentro = [&](uint32_t dir, uint32_t bytes, uint32_t tam) { return dir >= kBase && dir - kBase + uint64_t(bytes) <= tam; };
  for (uint32_t i = 0; i < r.n_copias; ++i) {
    const Copia& c = r.copias[i];
    if (!dentro(c.destino, 4 * c.palabras, tam_nueva) || !dentro(c.origen, 4 * c.palabras, tam_vieja)) return false;
    std::memcpy(nueva + (c.destino - kBase), vieja + (c.origen - kBase), 4 * size_t(c.palabras));
  }
  for (uint32_t i = 0; i < r.n_puntos; ++i) {
    const Punto& p = r.puntos[i];
    if (!dentro(p.destino, 4, tam_nueva)) return false;
    uint8_t* d = nueva + (p.destino - kBase);
    E32(d, L32(d) + p.valor);
  }
  for (uint32_t i = 0; i < r.n_absolutas; ++i) {
    const Punto& p = r.absolutas[i];
    if (!dentro(p.destino, 4, tam_nueva)) return false;
    E32(nueva + (p.destino - kBase), p.valor);
  }
  // The data only the edition has, which its transplanted code uses: from the player's default.xex to their place in
  // the transplants' area (after .XBLD).
  const int variante = int(&r - kRecetas) + 1;
  for (const DatoPropio& d : kDatosPropios) {
    if (d.variante != variante) continue;
    if (!dentro(d.nueva, d.bytes, tam_nueva) || !dentro(d.origen, d.bytes, tam_vieja)) return false;
    std::memcpy(nueva + (d.nueva - kBase), vieja + (d.origen - kBase), d.bytes);
  }
  if (r.iso_idioma && r.iso_pais) {
    std::memset(nueva + (kSitioIsoIdioma - kBase), 0, 4);
    std::memset(nueva + (kSitioIsoPais - kBase), 0, 4);
    std::memcpy(nueva + (kSitioIsoIdioma - kBase), r.iso_idioma, std::min<size_t>(3, std::strlen(r.iso_idioma)));
    std::memcpy(nueva + (kSitioIsoPais - kBase), r.iso_pais, std::min<size_t>(3, std::strlen(r.iso_pais)));
  }
  return true;
}

// The Asian languages in the Spanish table, in the editions that use them.
bool PonerIdiomasAsiaticos(uint8_t* img, uint32_t tam) {
  const uint32_t fin = kSitioIdiomas + kPasoIdioma * uint32_t(std::size(kIdiomasAsiaticos));
  if (fin - kBase > tam) return false;
  for (uint32_t i = kSitioIdiomas; i < fin; i += 4) {
    if (L32(img + (i - kBase)) != 0) return false;
  }
  for (const IdiomaAsiatico& a : kIdiomasAsiaticos) {
    if (L32(img + (kTablaIdiomas + 20 * a.fila - kBase)) != a.id_espanol) return false;
  }
  E32(img + (kSeparadoresIngles - kBase), kSeparadores);
  uint32_t sitio = kSitioIdiomas;
  for (const IdiomaAsiatico& a : kIdiomasAsiaticos) {
    const uint32_t archivo = sitio + 0x10, fuentes = sitio + 0x30;
    std::memcpy(img + (sitio - kBase), a.nombre, std::strlen(a.nombre));
    std::memcpy(img + (archivo - kBase), a.archivo, std::strlen(a.archivo));
    std::memcpy(img + (fuentes - kBase), img + (kFuentesIngles - kBase), kBytesFuentes);
    for (const auto& f : a.fuente) E32(img + (fuentes + f.sitio - kBase), f.valor);
    uint8_t* fila = img + (kTablaIdiomas + 20 * a.fila - kBase);
    const uint32_t valores[] = {a.id, sitio, archivo, fuentes, kSeparadoresIngles};
    for (uint32_t k = 0; k < 5; ++k) E32(fila + 4 * k, valores[k]);
    sitio += kPasoIdioma;
  }
  return true;
}

// Two texts each executable has fixed in its code, and the Spanish one's runs here: the end of the video names
// ("_pal"; in USA and Asia "_ntsc": without this they found none of their disc's and skipped them) and that of the
// credits in English ("UK_"; in USA "NA_"). Only that function uses them. They fit in their room.
constexpr uint32_t kFinalDeVideos = 0x82078AB0, kInicioDeCreditos = 0x82077254;
bool PonerTextosNtsc(uint8_t* img, uint32_t tam, bool usa) {
  if (kFinalDeVideos + 8 - kBase > tam) return false;
  uint8_t* videos = img + (kFinalDeVideos - kBase);
  uint8_t* creditos = img + (kInicioDeCreditos - kBase);
  if (std::memcmp(videos, "_pal\0\0\0", 8) != 0 || (usa && std::memcmp(creditos, "UK_", 4) != 0)) return false;
  std::memcpy(videos, "_ntsc\0\0", 8);
  if (usa) std::memcpy(creditos, "NA_", 4);
  return true;
}

// The edition's header with the Spanish entry point and TLS address.
std::vector<uint8_t> CabeceraEspanola(const rex::xex2_header* h, uint32_t tls_edicion) {
  const uint32_t tam = h->header_size;
  std::vector<uint8_t> c(tam);
  std::memcpy(c.data(), h, tam);
  auto* nueva = reinterpret_cast<rex::xex2_header*>(c.data());
  for (uint32_t i = 0; i < nueva->header_count; ++i) {
    auto& o = nueva->headers[i];
    if (o.key == rex::XEX_HEADER_ENTRY_POINT) {
      o.value = kEntradaEspanol;
    } else if (o.key == rex::XEX_HEADER_TLS_INFO && uint32_t(o.offset) + sizeof(rex::xex2_opt_tls_info) <= tam) {
      auto* tls = reinterpret_cast<rex::xex2_opt_tls_info*>(c.data() + uint32_t(o.offset));
      if (tls->raw_data_address == tls_edicion) tls->raw_data_address = kTlsEspanol;
    }
  }
  return c;
}

// The index of ZZDATA (NFS\\ZDIR.BIN): little-endian records of 24 bytes (name hash, file, sector in it, sector
// overall, bytes, checksum). The hash is the game's bStringHash of the upper-case name.
bool DiscoTraeTextos(const char* idioma) {
  using rex::X_STATUS;
  auto* fs = rex::system::kernel_state()->file_system();
  auto* entrada = fs ? fs->ResolvePath("game:\\NFS\\ZDIR.BIN") : nullptr;
  if (!entrada || entrada->size() < 24 || entrada->size() > (4u << 20)) return false;
  rex::filesystem::File* archivo = nullptr;
  if (entrada->Open(rex::filesystem::FileAccess::kGenericRead, &archivo) != X_STATUS_SUCCESS || !archivo) return false;
  std::vector<uint8_t> indice(entrada->size());
  size_t leidos = 0;
  const bool ok = archivo->ReadSync(std::span<uint8_t>(indice), 0, &leidos) == X_STATUS_SUCCESS;
  archivo->Destroy();
  if (!ok) return false;
  uint32_t huella = 0xFFFFFFFFu;
  for (const char c : std::string("LANGUAGES\\") + idioma + ".BIN") huella = huella * 33 + uint8_t(c);
  for (size_t i = 0; i + 24 <= leidos; i += 24) {
    uint32_t h, bytes;
    std::memcpy(&h, indice.data() + i, 4);
    std::memcpy(&bytes, indice.data() + i + 16, 4);
    if (h == huella) return bytes > 0x8000;
  }
  return false;
}

bool DiscoTraeVideos(const char* idioma) {
  auto* fs = rex::system::kernel_state()->file_system();
  for (const char* final_nombre : {"_pal.wmv", "_ntsc.wmv"}) {
    if (fs && fs->ResolvePath(std::string("game:\\Movies\\storyfmv_rap30_") + idioma + final_nombre)) return true;
  }
  return false;
}

// The menu's Language row, for the game. Only the five with an edition of their own in the European table: the others
// (Polish and Russian are fan translations in another language's place; Korean, Chinese and Japanese need the fonts of
// their disc) leave the disc's. So does a language whose texts the disc does not have.
void ElegirIdioma() {
  static constexpr struct {
    const char *clave, *archivo, *video;
  } kElegibles[] = {{"English", "ENGLISH", "english"}, {"French", "FRENCH", "french"}, {"German", "GERMAN", "german"},
                    {"Italian", "ITALIAN", "italian"}, {"Spanish", "SPANISH", "spanish"}};
  if (REXCVAR_GET(nfsmw_idioma) >= 0) return;  // the key in the file wins
  const std::string pedido = rex::cvar::GetFlagByName("language");
  for (int n = 0; n < int(std::size(kElegibles)); ++n) {
    if (pedido != kElegibles[n].clave) continue;
    if (n == g_idioma.load()) return;
    if (!DiscoTraeTextos(kElegibles[n].archivo)) {
      REXLOG_INFO("[ediciones] idioma del menu {}: el disco no trae sus textos; sigue el del disco ({})", pedido,
                  g_idioma.load());
      return;
    }
    g_videos_disco = !DiscoTraeVideos(kElegibles[n].video);
    g_elegido = n;
    REXLOG_INFO("[ediciones] idioma del menu {}: el juego usa el {} (el del disco es el {}); videos {}", pedido, n,
                g_idioma.load(), g_videos_disco.load() ? "del disco" : "en ese idioma");
    return;
  }
}

bool Convertir(rex::runtime::XexModule* m) {
  static bool hecho = false;
  if (hecho || !m || !m->xex_header() || !m->base_address()) return false;
  const uint32_t base = m->base_address();
  if (base != kBase) return false;
  const uint8_t* img = m->memory()->TranslateVirtual(base);
  const uint32_t tam = m->image_size();
  const uint64_t h = Huella(img, tam);
  ComprobarCodigo(img, tam);
  if (h == kHuellaEspanol) {
    hecho = true;
    g_subtitulos_siempre = SubtitulosSiempre(img, tam, kSaltoSubtitulosEspanol);
    g_idioma = IdiomaDe(img, tam, kSetDefaultLanguage, -1, -1);
    g_edicion = g_idioma == 4 ? "PAL espanol" : g_idioma == 1 ? "PAL frances" : g_idioma == 2 ? "PAL aleman"
                : g_idioma == 3 ? "PAL italiano" : "PAL (disposicion del espanol)";
    REXLOG_INFO("[ediciones] {} (huella {:016X}): sin recolocar; idioma {}", g_edicion, h, g_idioma.load());
    ElegirIdioma();
    return false;
  }
  const Receta* r = nullptr;
  for (const Receta& c : kRecetas) {
    if (c.huella == h) r = &c;
  }
  if (!r) {
    REXLOG_ERROR("[ediciones] default.xex desconocido (huella {:016X}): no es ninguna edicion conocida; se usa tal cual "
                 "y el juego puede no funcionar",
                 h);
    return false;
  }
  hecho = true;
  const int idioma = IdiomaDe(img, tam, r->dir_idioma, r->consola_idioma, r->consola_valor);
  const bool subtitulos = std::strcmp(r->nombre, "PAL ingles") == 0 && SubtitulosSiempre(img, tam, kSaltoSubtitulosIngles);
  const std::vector<uint8_t> cab = CabeceraEspanola(m->xex_header(), r->tls);
  int asiaticos = 0, ntsc = 0;
  const bool ok = m->ReplaceHeaderAndImage(
      cab.data(), cab.size(), [&](const uint8_t* vieja, uint32_t tv, uint8_t* nueva, uint32_t tn) {
        if (!Aplicar(*r, vieja, tv, nueva, tn)) return false;
        if (idioma >= 8 && idioma <= 10) asiaticos = PonerIdiomasAsiaticos(nueva, tn) ? 1 : -1;
        if (std::strcmp(r->nombre, "PAL ingles") != 0) {  // the other recipes are NTSC: USA, Japan, Korea and China
          ntsc = PonerTextosNtsc(nueva, tn, std::strcmp(r->nombre, "USA") == 0) ? 1 : -1;
        }
        return true;
      });
  if (asiaticos > 0) {
    REXLOG_INFO("[ediciones] coreano, chino y japones puestos en la tabla de idiomas");
  } else if (asiaticos < 0) {
    REXLOG_ERROR("[ediciones] la tabla de idiomas no es la esperada: sin coreano, chino ni japones");
  }
  if (ntsc > 0) {
    REXLOG_INFO("[ediciones] videos de la edicion: _ntsc");
  } else if (ntsc < 0) {
    REXLOG_ERROR("[ediciones] el final del nombre de los videos no es el esperado: no se veran los de su disco");
  }
  if (!ok) {
    REXLOG_ERROR("[ediciones] {}: no se pudo recolocar su default.xex; se usa tal cual", r->nombre);
    return false;
  }
  g_edicion = r->nombre;
  g_idioma = idioma;
  g_iso = r->iso_idioma != nullptr;
  g_subtitulos_siempre = subtitulos;
  g_variante = int(r - kRecetas) + 1;
  REXLOG_INFO("[ediciones] {} (huella {:016X}): recolocada en la disposicion del espanol ({} copias, {} punteros, {} "
              "absolutas); idioma {}{}{}",
              r->nombre, h, r->n_copias, r->n_puntos, r->n_absolutas, idioma,
              r->iso_idioma ? fmt::format(", codigos ISO {}/{}", r->iso_idioma, r->iso_pais) : std::string(),
              subtitulos ? ", subtitulos siempre (parche de la traduccion polaca)" : "");
  ElegirIdioma();
  return true;
}

int Idioma() {
  static const int forzado = REXCVAR_GET(nfsmw_idioma);
  if (forzado >= 0) return forzado;
  const int elegido = g_elegido.load(std::memory_order_relaxed);
  if (elegido >= 0) return elegido;
  return g_idioma.load(std::memory_order_relaxed);
}

int Variante() {
  return g_variante.load(std::memory_order_relaxed);
}

// lr is the Spanish return address `espanola`, or its equivalent in the edition's transplanted code.
bool EsVuelta(uint32_t lr, uint32_t espanola) {
  if (lr == espanola) return true;
  const int v = Variante();
  for (const Vuelta& x : kVueltas) {
    if (x.variante == v && x.espanola == espanola && x.nueva == lr) return true;
  }
  return false;
}

// The first call to each transplanted function, to the log (once).
void Visto(uint32_t espanola, uint32_t trasplantada) {
  static std::atomic<uint32_t> vistas[64];
  for (auto& v : vistas) {
    uint32_t actual = v.load(std::memory_order_relaxed);
    if (actual == espanola) return;
    if (actual == 0 && v.compare_exchange_strong(actual, espanola)) {
      REXLOG_INFO("[ediciones] {}: sub_{:08X} usa su codigo propio (sub_{:08X})", g_edicion, espanola, trasplantada);
      return;
    }
    if (actual == espanola) return;
  }
}

}  // namespace

void Registrar() {
  if (!REXCVAR_GET(nfsmw_ediciones)) return;
  rex::system::UserModule::SetXexConverter([](rex::runtime::XexModule* m) { return Convertir(m); });
}

}  // namespace nfsmw::ediciones

// SetDefaultLanguage: li r3,<idioma>; b SetLanguage.
REX_HOOK_RAW(sub_822BCD10) {
  const int idioma = nfsmw::ediciones::Idioma();
  ctx.r3.s64 = idioma >= 0 ? idioma : 4;
  __imp__sub_822BCBD0(ctx, base);
}

// SetLanguage: the call at the start (sub_823B4A38, li r3,4) with the edition's language.
REX_HOOK_RAW(sub_822BCBD0) {
  if (nfsmw::ediciones::EsVuelta(uint32_t(ctx.lr), nfsmw::ediciones::kVueltaArranque)) {
    const int idioma = nfsmw::ediciones::Idioma();
    if (idioma >= 0) ctx.r3.s64 = idioma;
  }
  __imp__sub_822BCBD0(ctx, base);
}

// A movie's name, "%sMOVIES\\%s_<language>_pal.wmv" (r3 destination, r5 name, r6 language). With a language chosen in
// the menu that the disc has no movies for, the disc's: otherwise they are not found and the game skips them.
REX_HOOK_RAW(sub_82282E98) {
  if (nfsmw::ediciones::g_videos_disco.load(std::memory_order_relaxed)) {
    ctx.r6.s64 = nfsmw::ediciones::g_idioma.load(std::memory_order_relaxed);
  }
  __imp__sub_82282E98(ctx, base);
}

// The default language (li r3,4; blr).
REX_HOOK_RAW(sub_8245FD70) {
  const int idioma = nfsmw::ediciones::Idioma();
  ctx.r3.s64 = idioma >= 0 ? idioma : 4;
}

// Cutscene subtitles with the Polish translation's patch: the same as its sub_822874E0 with the beq removed
// (sub_82287B78 and then, always, the load of sub_82287558).
REX_HOOK_RAW(sub_822874E0) {
  if (!nfsmw::ediciones::g_subtitulos_siempre.load(std::memory_order_relaxed)) {
    __imp__sub_822874E0(ctx, base);
    return;
  }
  const uint64_t objeto = ctx.r3.u64, arg = ctx.r4.u64;
  __imp__sub_82287B78(ctx, base);
  ctx.r3.u64 = objeto;
  ctx.r4.u64 = arg;
  __imp__sub_82287558(ctx, base);
}

// ISO code of the language and the country: the editions without a table return their own.
REX_HOOK_RAW(sub_823AF018) {
  if (nfsmw::ediciones::g_iso.load(std::memory_order_relaxed)) {
    ctx.r3.u64 = nfsmw::ediciones::kSitioIsoIdioma;
    return;
  }
  __imp__sub_823AF018(ctx, base);
}
REX_HOOK_RAW(sub_823AF0F8) {
  if (nfsmw::ediciones::g_iso.load(std::memory_order_relaxed)) {
    ctx.r3.u64 = nfsmw::ediciones::kSitioIsoPais;
    return;
  }
  __imp__sub_823AF0F8(ctx, base);
}

// The other editions' own code: the Spanish function calls theirs.
#include "nfsmw_trasplantes.inc"
