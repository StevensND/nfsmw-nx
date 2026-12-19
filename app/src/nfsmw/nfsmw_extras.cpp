//nfsmw - EXTRA CONTENT THE XBOX 360 VERSION HAS ON THE DISC BUT DOES NOT TURN ON
//
// Both are on by default. Neither can be seen in the Xbox 360 version as it was sold. They are turned on by writing one
// byte of the game's data from the Swap (nfsmw_motor/anillo.cpp), without new hooks: the game's code does not change.
//
// BLACK EDITION (nfsmw_black_edition)
//   The "Black Edition content" patch of Xenia Canary (tuhana; game-patches, 454107D9): be32 0x82A2CE04 = 0x00000100,
//   that is, byte 0x82A2CE06 set to 1. It is the mark of GetIsCollectorsEdition() (UnlockSystem: IsBonusCarCEOnly cars
//   and unlocks). Its five reads in the generated code are lbz from memory (REX_LOAD_D_U8), not folded constants, so
//   leaving the byte at 1 is enough. The same address in the six executables (PAL, NTSC-U, NTSC-J).
//
// UNDERGROUND 2 BONUS (nfsmw_bonus_ug2)
//   On the other consoles, the first time the career's car lot is entered the game looks for NFSU2 saves
//   (MemoryCard::StartListingOldSaveFiles; on the GameCube "NFSU2*") and, if there are any, shows a message and gives
//   10,000 once (CareerSettings::AwardOneTimeCashBonus, bit CS_ONE_TIME_CASH_BONUS). On the Xbox 360 the search is
//   empty: sub_8228A798 sets byte 45 to 1 and jumps to EndListingOldSaveFiles (sub_8228A7A8), which reads
//   m_bOldSaveFileExists, byte 44 of the MemoryCard object; nobody sets it to 1 and the bonus never comes. The object
//   (228 bytes) is made by sub_82289598, which leaves its pointer at 0x82A2C600; sub_82289760 initialises it with byte
//   44 at 0. Here, if there is a save of the UG2 port (nfsu2-sw saves in <game>/UDATA, on the Switch
//   sdmc:/switch/nfsu2x/game/UDATA), byte 44 is set to 1 and the game does the rest: its message and its 10,000. New
//   careers only: one that has been through the car lot already has the bit set.

#include <dirent.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>
#include <cstdint>
#include <cstring>
#include <string>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>

REXCVAR_DEFINE_BOOL(nfsmw_black_edition, true, "NFSMW",
                    "13/12/2026: el contenido de la Black Edition (coches y desbloqueos de GetIsCollectorsEdition), "
                    "como el parche de Xenia Canary. Esta en el disco; la 360 normal no lo activa. false = como la 360")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_bonus_ug2, true, "NFSMW",
                    "13/12/2026: los 10.000 de una partida de Underground 2 al entrar por primera vez al concesionario "
                    "de una carrera nueva, si hay una partida del port de UG2 (nfsmw_bonus_ug2_carpeta). La 360 no lo "
                    "busca. false = como la 360")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(nfsmw_bonus_ug2_carpeta, "sdmc:/switch/nfsu2x/game/UDATA", "NFSMW",
                      "La carpeta UDATA del port de NFSU2 (nfsu2-sw) donde buscar una partida para nfsmw_bonus_ug2")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_diag_luz, false, "NFSMW",
                    "13/12/2026, solo diagnostico del salto de luz de Heritage Heights: cada 0,5 s la lluvia y su "
                    "niebla (eViews[1].Precipitation) y las regiones de niebla que tocan la camara, y en el momento cada "
                    "region de niebla que se carga o se descarga con el escenario")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace nfsmw::extras {
namespace {

constexpr uint32_t kMarcaBlackEdition = 0x82A2CE06;  // GetIsCollectorsEdition()
constexpr uint32_t kPunteroMemoryCard = 0x82A2C600;  // MemoryCard::GetInstance()
constexpr uint32_t kPartidaAntiguaEnMemoryCard = 44;  // m_bOldSaveFileExists

uint32_t Leer32(const uint8_t* base, uint32_t direccion) {
  const uint8_t* p = base + direccion;
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

// UDATA/<title>/<save>/...: there is a save if some title folder has something in it.
bool HayPartidaDeUg2(const std::string& udata) {
  DIR* d = opendir(udata.c_str());
  if (!d) return false;
  bool hay = false;
  while (const dirent* e = readdir(d)) {
    const std::string nombre = e->d_name;
    if (nombre == "." || nombre == "..") continue;
    if (DIR* titulo = opendir((udata + "/" + nombre).c_str())) {
      while (const dirent* f = readdir(titulo)) {
        const std::string dentro = f->d_name;
        if (dentro != "." && dentro != "..") {
          hay = true;
          break;
        }
      }
      closedir(titulo);
    }
    if (hay) break;
  }
  closedir(d);
  return hay;
}

float LeerF32(const uint8_t* base, uint32_t direccion) {
  const uint32_t v = Leer32(base, direccion);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}

bool EsPuntero(uint32_t p) { return p >= 0x80000000u && p < 0xC0000000u && !(p & 3); }

// RAIN DIAGNOSTICS (nfsmw_diag_lluvia). Rain: NoRain +0x4, NoRainAhead +0x8, inTunnel +0xC, inOverpass +0x10, MyView
// +0x48, intensity +0x4C, CloudIntensity +0x50, fogR/G/B +0x120, DesiredIntensity +0x2E8, DesiredCloudyness +0x2EC,
// RoadDampness +0x2F4, WeatherTime +0x310, DesiredWeatherTime +0x314. CloudIntensity is the strength of the rain fog
// tint DoTinting (ScreenEffects) puts over the whole screen. eView is shifted 8 bytes on the Xbox 360 (pCamera at
// +0x40 and not +0x38), so the Precipitation pointer is searched for, as the one whose MyView points back at the
// view.
constexpr uint32_t kVistaJugador1 = 0x82A38070u + 112;  // eViews[EVIEW_PLAYER1]

[[maybe_unused]] void DiagnosticarLluvia(const uint8_t* base) {
  static uint32_t desplazamiento = 0;
  uint32_t rain = 0;
  if (desplazamiento) {
    rain = Leer32(base, kVistaJugador1 + desplazamiento);
    if (!EsPuntero(rain) || Leer32(base, rain + 0x48) != kVistaJugador1) rain = 0;
  }
  if (!rain) {
    for (uint32_t d = 0x58; d <= 0x78; d += 4) {
      const uint32_t p = Leer32(base, kVistaJugador1 + d);
      if (EsPuntero(p) && Leer32(base, p + 0x48) == kVistaJugador1) {
        if (d != desplazamiento) REXLOG_INFO("[lluvia] Precipitation en eView+0x{:X} = {:08X}", d, p);
        desplazamiento = d;
        rain = p;
        break;
      }
    }
  }
  if (!rain) return;
  using Reloj = std::chrono::steady_clock;
  static Reloj::time_point siguiente{};
  static uint32_t estado_anterior = ~0u;
  const uint32_t estado = (Leer32(base, rain + 0x4) & 0xFF) | (Leer32(base, rain + 0x8) & 0xFF) << 8 |
                          (Leer32(base, rain + 0xC) & 0xFF) << 16 | (Leer32(base, rain + 0x10) & 0xFF) << 24;
  const auto ahora = Reloj::now();
  if (ahora < siguiente && estado == estado_anterior) return;
  siguiente = ahora + std::chrono::milliseconds(500);
  estado_anterior = estado;
  REXLOG_INFO(
      "[lluvia] lluvia {:.3f}->{:.3f} nubes {:.3f}->{:.3f} niebla {},{},{} humedad {:.3f} tiempo {:.3f}->{:.3f} "
      "norain {} delante {} tunel {} paso {}",
      LeerF32(base, rain + 0x4C), LeerF32(base, rain + 0x2E8), LeerF32(base, rain + 0x50), LeerF32(base, rain + 0x2EC),
      Leer32(base, rain + 0x120), Leer32(base, rain + 0x124), Leer32(base, rain + 0x128), LeerF32(base, rain + 0x2F4),
      LeerF32(base, rain + 0x310), LeerF32(base, rain + 0x314), estado & 0xFF, (estado >> 8) & 0xFF,
      (estado >> 16) & 0xFF, estado >> 24);
}

// THE SCREEN EFFECTS: ScreenEffectDB (0x1E8 bytes) with MyView +0, SE_inf[5] +0x4 (12 bytes: Controller, frameNum,
// active) and SE_data[5] +0x40 (0x50 bytes: r, g, b, a, intensity +0x10, data[14] +0x14). Types: 0 tint, 1 motion
// blur, 2 visual signature, 3 tunnel glare (SE_GLARE, DoTunnelBloom), 4 menu blur. The pointer whose +0 points at the
// view is searched for in eViews[1]. It is noted when an effect turns on or off or its intensity changes by more than
// 0.02 since the last note.
void DiagnosticarEfectos(const uint8_t* base) {
  static uint32_t desplazamiento = 0;
  uint32_t db = desplazamiento ? Leer32(base, kVistaJugador1 + desplazamiento) : 0;
  if (!EsPuntero(db) || Leer32(base, db) != kVistaJugador1) {
    db = 0;
    for (uint32_t d = 0x50; d <= 0x78; d += 4) {
      const uint32_t p = Leer32(base, kVistaJugador1 + d);
      if (EsPuntero(p) && Leer32(base, p) == kVistaJugador1) {
        if (d != desplazamiento) REXLOG_INFO("[efectos] ScreenEffects en eView+0x{:X} = {:08X}", d, p);
        desplazamiento = d;
        db = p;
        break;
      }
    }
  }
  if (!db) return;
  static float anotada[5] = {-1, -1, -1, -1, -1};
  static uint32_t activo_anotado[5] = {~0u, ~0u, ~0u, ~0u, ~0u};
  static uint32_t lineas = 0;
  for (uint32_t t = 0; t < 5; ++t) {
    const uint32_t activo = Leer32(base, db + 0x4 + t * 12 + 8);
    const uint32_t def = db + 0x40 + t * 0x50;
    const float intensidad = LeerF32(base, def + 0x10);
    if (activo == activo_anotado[t] && std::fabs(intensidad - anotada[t]) <= 0.02f) continue;
    activo_anotado[t] = activo;
    anotada[t] = intensidad;
    if (++lineas > 20000) continue;
    REXLOG_INFO("[efectos] {} activo {} intensidad {:.3f} color {:.0f},{:.0f},{:.0f},{:.0f} datos {:.3f} {:.1f} {:.1f}",
                t, activo, intensidad, LeerF32(base, def), LeerF32(base, def + 4), LeerF32(base, def + 8),
                LeerF32(base, def + 12), LeerF32(base, def + 0x18), LeerF32(base, def + 0x1C),
                LeerF32(base, def + 0x20));
  }
}

// THE FOG REGIONS (WeatherMan). They come with the scenery in BCHUNK_GENERIC_REGIONS chunks (0x34250):
// LoaderWeatherMan (824C6168) puts them in with AddRegion (824C64A8) in RegionLists[type] (0x82C59D48, 9 bTList of 8
// bytes: next +0, previous +4; the end of the list is the header itself) and UnloaderWeatherMan (824C6330) takes them
// out. CalculateRegionInfo mixes the distance fog of those that have the camera inside their radius, with a soft fall
// between FarFalloffStart and Radius; if one is unloaded with the camera inside, the fog jumps at once. GenericRegion
// (164 bytes): Name +0x8, Type +0x48, FogColour +0x4C, FogStart +0x50, PositionX/Y +0x58/+0x5C, Radius +0x64,
// Intensity +0x68, FarFalloffStart +0x6C, modifier +0x94, effect +0x9C.
constexpr uint32_t kRegionLists = 0x82C59D48u;
constexpr const char* kTiposRegion[9] = {"lluvia", "niebla", "nieve", "viento", "despejado",
                                         "tunel", "horizonte", "volumen", "resplandor"};

std::string NombreRegion(const uint8_t* base, uint32_t region) {
  const char* p = reinterpret_cast<const char*>(base + region + 0x8);
  return std::string(p, strnlen(p, 32));
}

[[maybe_unused]] void DiagnosticarRegiones(const uint8_t* base) {
  const uint32_t camara = Leer32(base, kVistaJugador1 + 64);  // eViews[1].pCamera (nfsmw_motor/anillo.cpp)
  if (!EsPuntero(camara)) return;
  const float cx = LeerF32(base, camara + 64), cy = LeerF32(base, camara + 68);
  {
    // Raw dump every 10 s.
    static std::chrono::steady_clock::time_point crudo{};
    const auto t = std::chrono::steady_clock::now();
    if (t >= crudo) {
      crudo = t + std::chrono::seconds(10);
      std::string s;
      for (uint32_t i = 0; i < 9; ++i)
        s += fmt::format(" {}:{}/{:08X}", i, Leer32(base, 0x82A2D3C0u + i * 4), Leer32(base, kRegionLists + i * 8));
      REXLOG_INFO("[luz crudo] RegionCount/cabeza{}", s);
      s.clear();
      for (uint32_t o = 0; o < 0x80; o += 4) s += fmt::format(" {:02X}:{:08X}", o, Leer32(base, kVistaJugador1 + o));
      REXLOG_INFO("[luz crudo] eViews[1]{}", s);
    }
  }
  static std::vector<uint32_t> anteriores[9];
  using Reloj = std::chrono::steady_clock;
  static Reloj::time_point siguiente{};
  const auto ahora = Reloj::now();
  const bool toca = ahora >= siguiente;
  if (toca) siguiente = ahora + std::chrono::milliseconds(500);
  for (uint32_t tipo = 0; tipo < 9; ++tipo) {
    if (tipo == 3 || tipo == 5 || tipo == 8) continue;  // wind, tunnel and glow do not touch the distance fog
    const uint32_t cabecera = kRegionLists + tipo * 8;
    std::vector<uint32_t> regiones;
    for (uint32_t r = Leer32(base, cabecera); r != cabecera && EsPuntero(r) && regiones.size() < 1024;
         r = Leer32(base, r))
      regiones.push_back(r);
    std::vector<uint32_t> ordenadas = regiones;
    std::sort(ordenadas.begin(), ordenadas.end());
    std::vector<uint32_t>& antes = anteriores[tipo];
    for (uint32_t r : ordenadas)
      if (!std::binary_search(antes.begin(), antes.end(), r)) {
        const float dx = LeerF32(base, r + 0x58) - cx, dy = LeerF32(base, r + 0x5C) - cy;
        REXLOG_INFO("[luz] region de {} CARGADA {} {:08X}: distancia {:.0f} radio {:.0f} caida {:.0f} intensidad "
                    "{:.3f} color {:06X} inicio {:.0f}",
                    kTiposRegion[tipo], NombreRegion(base, r), r, std::sqrt(dx * dx + dy * dy),
                    LeerF32(base, r + 0x64), LeerF32(base, r + 0x6C), LeerF32(base, r + 0x68),
                    Leer32(base, r + 0x4C) & 0xFFFFFF, LeerF32(base, r + 0x50));
      }
    for (uint32_t r : antes)
      if (!std::binary_search(ordenadas.begin(), ordenadas.end(), r))
        REXLOG_INFO("[luz] region de {} DESCARGADA {:08X} (quedan {})", kTiposRegion[tipo], r, ordenadas.size());
    antes = std::move(ordenadas);
    if (!toca) continue;
    std::string dentro;
    for (uint32_t r : regiones) {
      const float dx = LeerF32(base, r + 0x58) - cx, dy = LeerF32(base, r + 0x5C) - cy;
      const float distancia = std::sqrt(dx * dx + dy * dy), radio = LeerF32(base, r + 0x64);
      if (!(distancia < radio)) continue;
      dentro += fmt::format(" | {} d{:.0f}/{:.0f} efecto {:.3f} int {:.3f} col {:06X}", NombreRegion(base, r),
                            distancia, radio, LeerF32(base, r + 0x9C), LeerF32(base, r + 0x68),
                            Leer32(base, r + 0x4C) & 0xFFFFFF);
    }
    if (!dentro.empty() || tipo == 1)
      REXLOG_INFO("[luz] {} ({} cargadas) camara {:.0f},{:.0f}{}", kTiposRegion[tipo], regiones.size(), cx, cy,
                  dentro.empty() ? std::string(" | ninguna") : dentro);
  }
}

}  // namespace

// From the game's Swap (nfsmw_motor/anillo.cpp), once a frame on the game's thread.
void CadaFotograma(uint8_t* base) {
  static const bool black_edition = REXCVAR_GET(nfsmw_black_edition);
  static const bool bonus_ug2 = [] {
    if (!REXCVAR_GET(nfsmw_bonus_ug2)) return false;
    const std::string carpeta = REXCVAR_GET(nfsmw_bonus_ug2_carpeta);
    const bool hay = HayPartidaDeUg2(carpeta);
    REXLOG_INFO("[extras] bonus de UG2: {} partida en {}", hay ? "hay" : "no hay", carpeta);
    return hay;
  }();
  if (black_edition) {
    static bool anotado = false;
    if (!anotado) {
      anotado = true;
      REXLOG_INFO("[extras] Black Edition activada (byte {:08X} a 1)", kMarcaBlackEdition);
    }
    base[kMarcaBlackEdition] = 1;
  }
  static const bool diag_luz = REXCVAR_GET(nfsmw_diag_luz);
  if (diag_luz) {
    DiagnosticarEfectos(base);
  }
  if (bonus_ug2) {
    const uint32_t memory_card = Leer32(base, kPunteroMemoryCard);
    if (memory_card >= 0x80000000u && memory_card < 0xC0000000u) base[memory_card + kPartidaAntiguaEnMemoryCard] = 1;
  }
}

}  // namespace nfsmw::extras
