//The game's Draw* and their FlushState, for the deko3d renderer at Direct3D level.
//
// A minimal layer: the game's setters keep the device's mirror, and only what talks to the GPU is replaced here. A Draw*
// does what the original does with the mirror (VGT_INDX_OFFSET, FlushState) and, in place of writing the DRAW_INDX in
// the ring, sends the device's snapshot and the call to the render thread (backend/queued.h), which draws it with
// deko3d.
//
// FlushState (825A40C0) without packets: the same the "marker only" path leaves (nfsmw_d3d_registros_nativo.cpp): the
// game's streams (825A2D80, which writes the vertices' fetches in the mirror) and shader load (825A3AF0), in the same
// order and with the same conditions, and then the dirty masks as the original leaves them (LimpiarComoFlushState). The
// dumps' packets are not written: nobody would read them.
//
// The draw's path:
//   DrawVertices(dev r3, primitive r4, start r5, count r6) [82593A10]: if [dev+0x2D14] != start, it writes it and marks
//     bit 1<<61 of +0x28; FlushState; automatic indices from VGT_INDX_OFFSET = start.
//   DrawIndexedVertices(dev r3, -, -, start r6, count r7) [82593C50]: VGT_INDX_OFFSET to 0 (same bit); FlushState;
//     always a triangle list (4) with the IB of dev+12532 from index r6. The primitive and base vertex it receives are
//     not used (a version of the XDK compiled for the game).
// What is left out of the original: the DRAW_INDX and its segment change, the split in runs of 65,532 (the host draws at
// once), the tiling's deferred list (the engine draws the scene once at full size) and the visibility predicate
// (queries: consultas.cpp).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/types.h>

#include "renut_engine/gpu/backend/queued.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "bordes_menu.h"
#include "nfsmw_d3d.h"
#include "seleccion.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/render/draw.h"

using namespace renut::gpu;

REXCVAR_DEFINE_BOOL(nfsmw_diag_saltos, false, "NFSMW",
                    "14/12/2026, solo diagnostico: anota las constantes de los shaders que saltan de un fotograma a "
                    "otro mucho mas de lo normal (el salto de luz de Heritage Heights)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(nfsmw_bordes_fondos, true, "NFSMW",
                    "The front end's full-screen backgrounds reach the screen's edges (statistics, a rival's bio, the results photo, "
                    "the car viewer, the fades). The Xbox 360 leaves a border with the garage or the race showing round them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_IMPORT(__imp__sub_825A2D80, JuegoStreams, void(u32));   // streams: the vertices' fetches in the mirror
REX_IMPORT(__imp__sub_825A3AF0, JuegoShaders, void(u32));   // shader load (IM_LOAD to the scratch ring)

namespace renut::gpu {
// A draw that does not take the queue's short way (backend/queued.cpp, QueuePlainDraw): the base looks here whether it is being
// recorded into a command buffer or the game brings a declaration of its own, two things NFSMW does not do.
void DrawPlainOther(u32 device_va, u32 primitive, u32 start, u32 count, u32 base_vertex, bool indexed) {
  DrawCall call;
  call.primitive = primitive;
  call.indexed = indexed;
  (indexed ? call.start_index : call.start_vertex) = start;
  call.count = count;
  call.base_vertex = i32(base_vertex);
  QueueDraw(device_va, call, 0, 0);
}
}  // namespace renut::gpu

namespace deko3d_nfsmw {

namespace {

// JuegoStreams / JuegoShaders with a reused context of the thread. ImportFunction's form without a context
// (rex/hook.h) makes a PPCContext{} at each call: ~2.9 KB zeroed (the 128 vector registers included), up to twice a
// draw, on the game's thread; on the console that memset was ~15 % of that thread. The rest is the same as
// ImportFunction: r1 of the caller minus 0x70, its r13 and its FPSCR, which goes back to the caller. The other
// registers arrive with what the previous call left and not at zero: a function of the game does not read registers
// it is not passed (non-volatile ones are only saved and restored), so what it does is the same. A nested call on the
// same thread (if the game's came in here again) goes the usual way (a new context), so it does not overwrite the
// outer one's.
void LlamarJuego(const rex::ppc::ImportFunction<void(u32)> &funcion, u32 dev) {
  thread_local PPCContext reutilizado{};
  thread_local bool ocupado = false;
  if (ocupado) [[unlikely]] {
    funcion(dev);
    return;
  }
  ocupado = true;
  PPCContext *padre = rex::runtime::ThreadState::Get()->context();
  uint8_t *base = rex::system::kernel_state()->memory()->virtual_membase();
  PPCContext &ctx = reutilizado;
  ctx.r1 = padre->r1;
  ctx.r1.u32 -= 0x70;
  ctx.r13 = padre->r13;
  ctx.fpscr = padre->fpscr;
  funcion(ctx, base, dev);
  padre->fpscr = ctx.fpscr;
  ocupado = false;
}

}  // namespace

// An API wrote constants without marking them in m_Pending (8259B090 / 8259B1C8): from then on FlushStateSinPaquetes
// sends every group.
std::atomic<bool> g_escritura_sin_mascara{false};

void EscrituraSinMascara(u32 funcion) {
  if (!g_escritura_sin_mascara.exchange(true, std::memory_order_relaxed))
    REXLOG_INFO("[deko3d_d3d] API {:08X} sin cobertura de m_Pending: todos los grupos de constantes en cada dibujo "
              "durante el resto de la sesión", funcion);
}

bool Listo() {
  auto &s = State();
  return s.host_ready && !s.shutting_down.load(std::memory_order_acquire);
}

void FlushStateSinPaquetes(u32 dev, bool dibujo_inmediato) {
  Dispositivo d = DispositivoEn(dev);
  if (!d)
    return;
  u64 vs_entrada = d.Q(0x10), ps_entrada = d.Q(0x18);
  const u64 m30 = d.Q(0x30);
  if (m30) {
    if (m30 & d3d::kPendingStreams)
      LlamarJuego(JuegoStreams, dev);
    if (d.Q(0x30) & d3d::kPendingShaderLoad) {
      // Without marking every group. The load (sub_825A3AF0 and what it calls) neither writes to the constants
      // (+0x480..+0x2480) nor clears their masks (+0x10/+0x18; it only adds bits to +0x20/+0x28), and the engine
      // itself uploads what each new shader reads. Every group meant 76 on average a draw: 17 % of the game's thread
      // just to compare them.
      LlamarJuego(JuegoShaders, dev);
    }
  }
  (void)dibujo_inmediato;
  // The F constant groups this FlushState leaves clean go on to the next delta (backend/queued.cpp,
  // NoteFlushedConstantGroups): the Xbox 360 uploads exactly the marked groups. Once a write without a mask is seen
  // (8259B090 / 8259B1C8, below), every group from then on.
  if (g_escritura_sin_mascara.load(std::memory_order_relaxed)) [[unlikely]]
    vs_entrada = ps_entrada = ~u64(0);
  // And the state masks it cleans, which say what chunks may have changed (d3d_native.h, TagChunks). +0x30 whole even if it is
  // not cleaned: it only adds chunks. (All five are in d3d_nfsmw.h, where the engine adds them to the device's.)
  d3d::NoteFlushedMask(0, vs_entrada | d.Q(0x10));
  d3d::NoteFlushedMask(1, ps_entrada | d.Q(0x18));
  d3d::NoteFlushedMask(2, d.Q(0x20));
  d3d::NoteFlushedMask(3, d.Q(0x28));
  d3d::NoteFlushedMask(4, d.Q(0x30) | m30);
  d3d::MirrorVertexShader(d.bytes);
  // LimpiarComoFlushState: +0x30 only if it was not zero on entry; the dumped booleans leave their mask in +0x2CB0.
  const bool booleanos = (u32(d.Q(0x20)) & 0x80000000u) != 0;
  if (m30)
    d.SetQ(0x30, 0);
  for (const u32 campo : {0x10u, 0x18u, 0x20u, 0x28u}) {
    if (d.Q(campo))
      d.SetQ(campo, 0);
  }
  if (booleanos)
    d.SetQ(0x2CB0, 0xFFFFFFFFFF000000ull);
}

namespace {

constexpr u32 kIndiceBase = 0x2D14;  // VGT_INDX_OFFSET in the mirror (m_ValuesPacket.IndxOffset)
constexpr u32 kPrimitivaListaTriangulos = 4;

// What the original does with the mirror before FlushState (nfsmw_dibujo_f1.h, PrevioAlFlush).
void IndiceBase(Dispositivo d, u32 indice) {
  if (d.W(kIndiceBase) != indice) {
    d.SetW(kIndiceBase, indice);
    d.SetQ(0x28, d.Q(0x28) | (u64(1) << 61));
  }
}

// nfsmw_diag_saltos (diagnostics only): the pairs of shaders (VS and PS) that start or stop being drawn from one
// frame to the next, with how many draws and how many indices or vertices. From DrawVertices, DrawIndexedVertices and
// BeginVertices (the screen passes go through this one).
}  // namespace

#if REX_PLATFORM_SWITCH
extern "C" bool RexGmQueryProtect(uint8_t *address, size_t *length, int *out_access);  // core/guest_memory_switch.h
#endif

// The name of one of the game's textures from its D3D object. The object is the TextureInfoPlatInfo + 8; the
// TextureInfo points at its PlatInfo at +0 and has DebugName[24] at +0xC, NameHash at +0x24 and Width/Height at
// +0x44. The word that points at the PlatInfo is searched for in the game's memory: slow, once a texture and at most
// 40 textures (diagnostics only).
std::string NombreTextura(uint32_t tex) {
  static std::unordered_map<uint32_t, std::string> nombres;
  if (auto it = nombres.find(tex); it != nombres.end()) return it->second;
  // Only objects of the game's heap (the TextureInfoPlatInfo are at 0xBE......) and only with the streamer running:
  // the render targets (0x402E....) used up the 40 slots in the menu.
  if (tex < 0xB0000000u) return "-";
  if (nombres.size() >= 6) return "?";
  {
    const uint32_t tabla_va = uint32_t(*GuestPtr<const be_u32>(0x82C594D8u));
    const uint32_t cuantas_va = uint32_t(*GuestPtr<const be_u32>(0x82C594D8u + 4));
    if (tabla_va < 0x80000000u || !cuantas_va || cuantas_va >= 4096) return "-";
  }
  {
    // With tex-8 no TextureInfo shows up. A dump of what surrounds the object, to work out the structure.
    std::string v;
    for (int32_t o = -0x20; o < 0x40; o += 4) v += fmt::format(" {:08X}", uint32_t(*GuestPtr<const be_u32>(tex + o)));
    REXLOG_INFO("[saltos] memoria de {:08X}-0x20..+0x40:{}", tex, v);
  }
  // Several possible offsets of the pointer the TextureInfo keeps (from tex-0x20 to tex).
  uint32_t candidatos[9];
  for (int k = 0; k < 9; ++k) candidatos[k] = __builtin_bswap32(tex - uint32_t(k) * 4);
  const uint32_t buscado = candidatos[2];
  (void)buscado;
  std::string nombre = "sin TextureInfo en la memoria mapeada";
  // Only the memory of the streamer's ACTIVATED sections (TheTrackStreamer 0x82C594D8: +0 table of
  // TrackStreamingSection of 0x5C bytes, +4 how many; in each, +8 number, +0xC state, +0x4C pMemory, +0x54
  // LoadedSize): walking 0xA0000000-0xC0000000 whole reads unmapped memory.
  const auto r32 = [](uint32_t va) { return uint32_t(*GuestPtr<const be_u32>(va)); };
  const uint32_t tabla = r32(0x82C594D8u), cuantas = r32(0x82C594D8u + 4);
  static bool comprobada = false;
  if (!comprobada && tabla >= 0x80000000u && cuantas && cuantas < 4096) {
    comprobada = true;
    for (uint32_t k = 0; k < 3; ++k) {
      const char *n = reinterpret_cast<const char *>(GuestPtr<const u8>(tabla + k * 0x5C));
      REXLOG_INFO("[saltos] seccion {} del streamer: {} numero {} estado {} memoria {:08X} tamano {}", k,
                  std::string(n, strnlen(n, 8)), int16_t(uint16_t(*GuestPtr<const be_u16>(tabla + k * 0x5C + 8))),
                  r32(tabla + k * 0x5C + 0xC), r32(tabla + k * 0x5C + 0x4C), r32(tabla + k * 0x5C + 0x54));
    }
  }
  // The TextureInfo may be in the permanent packages: all of the game's memory, 0x80000000-0xC0000000, range by range
  // and only what is mapped (RexGmQueryProtect).
#if REX_PLATFORM_SWITCH
  for (uint64_t va = 0x80000000u; va < 0xC0000000u;) {
    uint8_t *host = const_cast<uint8_t *>(GuestPtr<const u8>(uint32_t(va)));
    size_t uniforme = 0;
    int acceso = 0;
    if (!host || !RexGmQueryProtect(host, &uniforme, &acceso) || !uniforme) {
      va += 0x10000;
      continue;
    }
    const uint64_t fin = std::min<uint64_t>(va + uniforme, 0xC0000000u);
    if (acceso == 3) {
      const auto *palabras = reinterpret_cast<const uint32_t *>(host);
      const uint64_t n = (fin - va) / 4;
      for (uint64_t i = 0; i + 30 < n; ++i) {
        int cand = -1;
        for (int k = 0; k < 9; ++k)
          if (palabras[i] == candidatos[k]) cand = k;
        if (cand < 0) continue;
        const u8 *info = reinterpret_cast<const u8 *>(palabras + i);
        const char *nm = reinterpret_cast<const char *>(info + 0xC);
        bool imprimible = nm[0] != 0;
        for (int q = 0; q < 24 && nm[q]; ++q)
          if (nm[q] < 32 || nm[q] > 126) imprimible = false;
        if (!imprimible) continue;
        const auto h16 = [&](uint32_t o) { return uint32_t(uint16_t(*reinterpret_cast<const be_u16 *>(info + o))); };
        nombre = fmt::format("{} ({}x{}, TextureInfo {:08X}, puntero a tex-{})", std::string(nm, strnlen(nm, 24)),
                             h16(0x44), h16(0x46), uint32_t(va + i * 4), cand * 4);
        nombres[tex] = nombre;
        return nombre;
      }
    }
    va = fin;
  }
#endif
  nombres[tex] = nombre;
  return nombre;
}

// The six textures of the jump, dumped once to the SD card (base level, as it is: Xenos tiling) with their fetch in
// front, to look at them on the PC.
void VolcarTexturaSalto(const u8 *cabecera) {
  static std::unordered_map<uint32_t, bool> hechas;
  const auto w = [&](uint32_t o) { return uint32_t(*reinterpret_cast<const be_u32 *>(cabecera + o)); };
  const uint32_t d1 = w(0x14), d2 = w(0x18);
  static const uint32_t objetivos[] = {0xAFDC7052u, 0xAFEE3052u, 0xB1CCD053u, 0xB225D054u, 0xB119A052u, 0xB8D99052u};
  bool es = false;
  for (uint32_t o : objetivos) es = es || o == d1;
  if (!es || hechas[d1]) return;
  hechas[d1] = true;
  const uint32_t ancho = (d2 & 0x1FFF) + 1, alto = ((d2 >> 13) & 0x1FFF) + 1, formato = d1 & 0x3F;
  const uint32_t bloque = formato == 0x12 ? 8 : 16;  // DXT1 / DXT2-5
  const uint32_t bx = (((ancho + 3) / 4) + 31) & ~31u, by = (((alto + 3) / 4) + 31) & ~31u;
  const uint32_t bytes = bx * by * bloque;
  const u8 *datos = GuestPhysicalPtr<const u8>(d1 & 0x1FFFF000u);
  if (!datos || bytes > (4u << 20)) return;
  char ruta[96];
  std::snprintf(ruta, sizeof(ruta), "sdmc:/switch/nfsmw-nx/logs/tex_%08X.bin", d1);
  if (FILE *f = std::fopen(ruta, "wb")) {
    std::fwrite(cabecera + 0x10, 1, 24, f);
    std::fwrite(datos, 1, bytes, f);
    std::fclose(f);
    REXLOG_INFO("[saltos] textura {:08X} volcada: {}x{} formato {:02X}, {} bytes en {}", d1, ancho, alto, formato, bytes,
                ruta);
  }
}

void DiagnosticarSaltos(Dispositivo d, uint32_t cuenta_dibujo) {
  struct Cuenta {
    uint32_t dibujos = 0, cuenta = 0;
  };
  static std::unordered_map<uint64_t, Cuenta> este, anterior;
  // The texture objects used in the frame (the device's 26 slots, dev+12704) that appear or disappear, with their
  // fetch (address and size): the game binds the models' textures again at the zone change.
  static std::unordered_map<uint32_t, uint32_t> texturas, texturas_antes;
  static uint32_t fotograma_actual = 0, vistos_fotogramas = 0;
  const uint32_t swap = d.W(d3d::kDeviceOffsetSwapCount);
  if (swap != fotograma_actual) {
    if (fotograma_actual + 1 == swap && vistos_fotogramas > 60) {
      uint32_t avisos_tex = 0;
      const auto anotar = [&](uint32_t tex, uint32_t usos, const char *que) {
        const auto *h = GuestPtr<const u8>(tex);
        if (!h || avisos_tex >= 16) return;
        ++avisos_tex;
        const auto w = [&](uint32_t o) { return uint32_t(*reinterpret_cast<const be_u32 *>(h + o)); };
        // The name is only looked for with the streamer in zone 904 or 916 (the stretch of the jump), so the limit is
        // not used up.
        const int32_t zona = int16_t(uint16_t(*GuestPtr<const be_u16>(0x82C594D8u + 222)));
        const bool objetivo = w(0x14) == 0xAFDC7052u || w(0x14) == 0xAFEE3052u;
        VolcarTexturaSalto(h);
        const std::string nombre_tex = "-";
        (void)objetivo;
        REXLOG_INFO("[saltos] fotograma {} zona {} textura {} {:08X} ({} dibujos) {}: fetch {:08X} {:08X} {:08X} {:08X} "
                    "{:08X} {:08X}",
                    fotograma_actual, zona, que, tex, usos, nombre_tex, w(0x10), w(0x14), w(0x18), w(0x1C), w(0x20),
                    w(0x24));
      };
      for (const auto &[t, n] : texturas)
        if (n >= 3 && !texturas_antes.count(t)) anotar(t, n, "APARECE");
      for (const auto &[t, n] : texturas_antes)
        if (n >= 3 && !texturas.count(t)) anotar(t, n, "DESAPARECE");
    }
    texturas_antes.swap(texturas);
    texturas.clear();
    // The wooded hillside that appears at the zone change and the flat backdrop of the mountain that disappears.
    // Every 60 frames: in which section of the streamer their texels are (TheTrackStreamer 0x82C594D8: table of 0x5C
    // bytes; +8 number, +0xB visible, +0xC state, +0x4C memory, +0x54 size).
    if ((swap % 60) == 0) {
      const auto r32 = [](uint32_t va) { return uint32_t(*GuestPtr<const be_u32>(va)); };
      const uint32_t tabla = r32(0x82C594D8u), cuantas = r32(0x82C594D8u + 4);
      if (tabla >= 0x80000000u && cuantas && cuantas < 4096) {
        static const uint32_t buscadas[] = {0xAFDC7000u, 0xAFEE3000u, 0xB1CCD000u, 0xB225D000u};
        std::string s;
        for (uint32_t b : buscadas) {
          std::string donde = "ninguna";
          for (uint32_t k = 0; k < cuantas; ++k) {
            const uint32_t e = tabla + k * 0x5C;
            const uint32_t mem = r32(e + 0x4C), tam = r32(e + 0x54);
            if (mem < 0x80000000u || !tam) continue;
            // the guest's memory and the physical one share the low 29 bits
            if (((b - mem) & 0x1FFFFFFFu) < tam) {
              donde = fmt::format("{} estado {} visible {}", int16_t(uint16_t(*GuestPtr<const be_u16>(e + 8))),
                                  r32(e + 0xC), int(*GuestPtr<const u8>(e + 0xB)));
              break;
            }
          }
          s += fmt::format(" | {:08X}: {}", b, donde);
        }
        const int32_t zona = int16_t(uint16_t(*GuestPtr<const be_u16>(0x82C594D8u + 222)));
        REXLOG_INFO("[saltos] fotograma {} zona {} secciones de las texturas{}", swap, zona, s);
        // The textures are in no section (permanent memory). The V/W/X/Y sections (2200-2599) of the visible lists
        // that are never loaded: whether they exist in the streamer's table, their state and size (on a change).
        std::string vwxy;
        for (uint32_t k = 0; k < cuantas; ++k) {
          const uint32_t e = tabla + k * 0x5C;
          const int32_t num = int16_t(uint16_t(*GuestPtr<const be_u16>(e + 8)));
          if (num < 2200 || num >= 2600) continue;
          vwxy += fmt::format(" {}:{}/{}/{}", num, r32(e + 0xC), int(*GuestPtr<const u8>(e + 0xB)), r32(e + 0x18));
        }
        static std::string vwxy_antes;
        if (vwxy != vwxy_antes) {
          vwxy_antes = vwxy;
          REXLOG_INFO("[saltos] zona {} secciones V-Y (numero:estado/visible/tamano):{}", zona, vwxy.empty() ? " ninguna" : vwxy);
        }
      }
    }
    if (fotograma_actual + 1 == swap && ++vistos_fotogramas > 60) {
      uint32_t avisos = 0;
      for (const auto &[k, c] : este)
        if (!anterior.count(k) && avisos < 12) {
          ++avisos;
          REXLOG_INFO("[saltos] fotograma {} APARECE vs {:08X} ps {:08X}: {} dibujos, {} indices o vertices",
                      fotograma_actual, uint32_t(k >> 32), uint32_t(k), c.dibujos, c.cuenta);
        }
      for (const auto &[k, c] : anterior)
        if (!este.count(k) && avisos < 24) {
          ++avisos;
          REXLOG_INFO("[saltos] fotograma {} DESAPARECE vs {:08X} ps {:08X}: tenia {} dibujos, {} indices o vertices",
                      fotograma_actual, uint32_t(k >> 32), uint32_t(k), c.dibujos, c.cuenta);
        }
    }
    anterior.swap(este);
    este.clear();
    fotograma_actual = swap;
  }
  const uint64_t clave = (uint64_t(d.W(d3d::kDeviceOffsetVertexShaderLive)) << 32) | d.W(d3d::kDeviceOffsetPixelShader);
  Cuenta &c = este[clave];
  ++c.dibujos;
  c.cuenta += cuenta_dibujo;
  for (uint32_t i = 0; i < 26; ++i)
    if (const uint32_t tex = d.W(12704 + i * 4)) ++texturas[tex];
}

// The screen passes (the visual treatment) go through BeginVertices / DrawVerticesUP: at each pair's first draw of
// the frame, the first 64 vertex and pixel constants that change by more than 0.02 since the previous frame.
void DiagnosticarConstantesPase(Dispositivo d) {
  struct Estado {
    float valor[128][4];
    uint32_t fotograma = 0, vistos = 0;
  };
  static std::unordered_map<uint64_t, std::unique_ptr<Estado>> estados;
  static uint32_t fotograma_lineas = 0, lineas = 0;
  const uint32_t swap = d.W(d3d::kDeviceOffsetSwapCount);
  if (swap != fotograma_lineas) {
    fotograma_lineas = swap;
    lineas = 0;
  }
  const uint64_t clave = (uint64_t(d.W(d3d::kDeviceOffsetVertexShaderLive)) << 32) | d.W(d3d::kDeviceOffsetPixelShader);
  std::unique_ptr<Estado> &e = estados[clave];
  if (!e) e = std::make_unique<Estado>();
  if (e->fotograma == swap) return;
  const bool comparar = e->vistos > 30 && e->fotograma + 1 == swap;
  e->fotograma = swap;
  ++e->vistos;
  for (uint32_t r = 0; r < 128; ++r) {
    const uint32_t base_reg = (r < 64 ? 0x780u : 0x1780u) + (r & 63) * 16;
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t bits = d.W(base_reg + c * 4);
      float v;
      std::memcpy(&v, &bits, 4);
      if (!std::isfinite(v)) v = 0.0f;
      if (comparar && std::fabs(v - e->valor[r][c]) > 0.02f && lineas < 24) {
        ++lineas;
        REXLOG_INFO("[pases] fotograma {} vs {:08X} ps {:08X} {}{}.{}: {:.4f} -> {:.4f}", swap, uint32_t(clave >> 32),
                    uint32_t(clave), r < 64 ? "c" : "pc", r & 63, "xyzw"[c], e->valor[r][c], v);
      }
      e->valor[r][c] = v;
    }
  }
}

void DiagnosticarSaltosDev(u32 dev, u32 cuenta_dibujo) {
  static const bool diag_saltos = REXCVAR_GET(nfsmw_diag_saltos);
  if (!diag_saltos) [[likely]]
    return;
  if (Dispositivo d = DispositivoEn(dev)) {
    DiagnosticarSaltos(d, cuenta_dibujo);
    (void)DiagnosticarConstantesPase;  // no changes at the jump; kept in case it is needed again
  }
}

namespace {

// void DrawVertices(D3DDevice*, D3DPRIMITIVETYPE, UINT StartVertex, UINT VertexCount) [82593A10]
void DrawVertices(u32 dev, u32 primitiva, u32 inicio, u32 cuenta) {
  Dispositivo d = DispositivoEn(dev);
  if (!d)
    return;
  IndiceBase(d, inicio);
  FlushStateSinPaquetes(dev, true);
  if (!Listo() || !cuenta)
    return;
  static const bool diag_saltos = REXCVAR_GET(nfsmw_diag_saltos);
  if (diag_saltos) [[unlikely]]
    DiagnosticarSaltos(d, cuenta);
  NotarDibujoConsulta(nullptr, 0, cuenta);  // nfsmw_diag_sol (diagnostics only)
  QueuePlainDraw(dev, primitiva & 0x3F, inicio, cuenta, 0, false);  // the base's short entry (port 1419)
}

// The menu's backgrounds that stop short of the screen's edges (bordes_menu.h). A lone quad of 32-byte vertices (the game's
// ePoly: x, y, z, colour, ...) with the menu's matrix in c0..c7. Called with the device already flushed (the vertices'
// address up to date). It moves its corners in the game's memory, which the game writes every frame, or leaves in 'foto'
// the box of the photo whose bands go black after it is drawn.
bordes::Fondo FondoDelMenu(Dispositivo d, u32 inicio, bordes::Caja &foto) {
  using bordes::Fondo;
  const auto *dev = reinterpret_cast<const d3d::Device *>(d.bytes);
  if (d.B(d3d::kDeviceOffsetStreamStrides) != 32 / 4)
    return Fondo::Ninguno;
  const u32 mezcla = u32(dev->m_ControlPacket.BlendControl0) & 0x1FFF1FFF;
  if ((mezcla != 0x07060706u && mezcla != 0x00010001u) || (u32(dev->m_ControlPacket.VteControl) & 0xF) != 0xF)
    return Fondo::Ninguno;
  constexpr u32 kFetch = 0x480, kConstantesVs = 0x780;
  float c[8];
  for (u32 i = 0; i < 8; ++i)
    c[i] = d.F(kConstantesVs + i * 4);
  if (c[1] != 0.0f || c[3] != 0.0f || c[4] != 0.0f || c[6] != 0.0f || c[7] != 0.0f || c[2] != 0.0f || c[0] == 0.0f || c[5] == 0.0f)
    return Fondo::Ninguno;
  const u32 v0 = d.W(kFetch + 95 * 8), v1 = d.W(kFetch + 95 * 8 + 4);
  const u32 palabras = (v1 >> 2) & 0xFFFFFF;
  if ((v1 & 3) != 2 || (u64(inicio) + 4) * 8 > palabras)  // 2: each word big-endian
    return Fondo::Ninguno;
  const u32 fisica = (v0 & 0x1FFFFFFC) + inicio * 32;
  be_u32 *vertices = GuestPhysicalPtr<be_u32>(fisica);
  bordes::Vertice v[4];
  for (u32 k = 0; k < 4; ++k)
    v[k] = {std::bit_cast<float>(u32(vertices[k * 8])) * c[0], std::bit_cast<float>(u32(vertices[k * 8 + 1])) * c[5],
            u32(vertices[k * 8 + 3])};
  const u32 t0 = d.W(kFetch), t1 = d.W(kFetch + 4), t2 = d.W(kFetch + 8);
  const u32 ancho = (t2 & 0x1FFF) + 1, alto = ((t2 >> 13) & 0x1FFF) + 1;
  bordes::Caja caja;
  const Fondo fondo = bordes::Clasificar(v, ancho, alto, mezcla == 0x07060706u, caja);
  if (fondo == Fondo::Ninguno) [[likely]]
    return fondo;
  if (fondo == Fondo::Vineta) {  // its texture's centre is transparent: otherwise it is a picture and stays as it is
    const u32 paso = ((t0 >> 22) & 0x1FF) << 5;
    if ((t1 & 0x3F) != 6 || paso < ancho)
      return Fondo::Ninguno;
    for (u32 i = 0; i < bordes::kMuestras; ++i) {
      u32 x, y;
      bordes::MuestraCentro(i, ancho, alto, x, y);
      if (*GuestPhysicalPtr<const u32>((t1 & 0x1FFFF000) + bordes::Texel32(x, y, paso, (t0 >> 31) != 0)) != 0)
        return Fondo::Ninguno;
    }
  }
  static u32 avisados = 0;  // the game's thread
  if (!(avisados & (1u << u32(fondo)))) {
    avisados |= 1u << u32(fondo);
    static constexpr const char *kNombres[] = {"", "black", "photo", "vignette", "layer"};
    REXLOG_INFO("[bordes] {}: x {:.3f}..{:.3f}, y {:.3f}..{:.3f}, colour {:08X}, texture {}x{}", kNombres[u32(fondo)], caja.x0,
                caja.x1, caja.y0, caja.y1, v[0].argb, ancho, alto);
  }
  if (fondo == Fondo::Foto) {
    foto = caja;
    return fondo;
  }
  for (u32 k = 0; k < 4; ++k) {
    vertices[k * 8] = std::bit_cast<u32>(bordes::Estirado(v[k].x, caja.x0, caja.x1) / c[0]);
    vertices[k * 8 + 1] = std::bit_cast<u32>(bordes::Estirado(v[k].y, caja.y0, caja.y1) / c[5]);
  }
  RexStoreCardsMarkPhysical(fisica, 4 * 32);
  return fondo;
}

void DrawVerticesConBordes(u32 dev, u32 primitiva, u32 inicio, u32 cuenta) {
  static const bool activo = REXCVAR_GET(nfsmw_bordes_fondos);
  Dispositivo d;
  if (cuenta != 4 || (primitiva & 0x3F) != 13 || !activo || !Listo() || !(d = DispositivoEn(dev))) {
    DrawVertices(dev, primitiva, inicio, cuenta);
    return;
  }
  IndiceBase(d, inicio);
  FlushStateSinPaquetes(dev, true);  // DrawVertices's own finds nothing left to flush
  bordes::Caja foto;
  const bordes::Fondo fondo = FondoDelMenu(d, inicio, foto);
  DrawVertices(dev, primitiva, inicio, cuenta);
  if (fondo != bordes::Fondo::Foto) [[likely]]
    return;
  const u32 x = d.W(d3d::kDeviceOffsetViewport), y = d.W(d3d::kDeviceOffsetViewport + 4);
  const u32 ancho = d.W(d3d::kDeviceOffsetViewport + 8), alto = d.W(d3d::kDeviceOffsetViewport + 12);
  if (x != 0 || y != 0 || ancho < 640 || alto < 480 || ancho > 4096 || alto > 4096)
    return;
  i32 arriba, abajo;
  bordes::FilasFuera(foto, alto, arriba, abajo);
  const float negro[4] = {0, 0, 0, 1};
  const ClearRect franjas[2] = {{0, 0, i32(ancho), arriba}, {0, abajo, i32(ancho), i32(alto)}};
  for (const ClearRect &r : franjas)
    if (r.y2 > r.y1)
      QueueClear(dev, 0x1, &r, negro, 1.0f, 0);
}

// void DrawIndexedVertices(D3DDevice*, -, -, UINT StartIndex, UINT IndexCount) [82593C50]
void DrawIndexedVertices(u32 dev, u32 /*r4*/, u32 /*r5*/, u32 inicio, u32 cuenta) {
  Dispositivo d = DispositivoEn(dev);
  if (!d)
    return;
  IndiceBase(d, 0);
  FlushStateSinPaquetes(dev, true);
  if (!Listo() || !cuenta || !d.W(d3d::kDeviceOffsetIndexBuffer))
    return;
  static const bool diag_saltos = REXCVAR_GET(nfsmw_diag_saltos);
  if (diag_saltos) [[unlikely]]
    DiagnosticarSaltos(d, cuenta);
  NotarDibujoConsulta(nullptr, 0, cuenta);  // nfsmw_diag_sol (diagnostics only)
  QueuePlainDraw(dev, kPrimitivaListaTriangulos, inicio, cuenta, 0, true);
}

// void FlushState(D3DDevice*) [825A40C0]: Clear/Resolve (through their partial dump 825A42E0, which is not this one)
// and other D3D functions call it too; without packets in every case.
void FlushState(u32 dev) {
  FlushStateSinPaquetes(dev);
}

}  // namespace
}  // namespace deko3d_nfsmw

DK_NFSMW_GANCHO(sub_82593A10, deko3d_nfsmw::DrawVerticesConBordes);
DK_NFSMW_GANCHO(sub_82593C50, deko3d_nfsmw::DrawIndexedVertices);
DK_NFSMW_GANCHO(sub_825A40C0, deko3d_nfsmw::FlushState);

// They have no direct callers (__imp__ or sub_) in the generated code and no hooks in app/src. The function registry
// uses the weak sub_* aliases: these hooks cover the indirect calls without generating the code again. 8259B090
// clears bits and hands out write pointers; 8259B1C8 copies without marking dirty.
REX_EXTERN(__imp__sub_8259B090);
REX_HOOK_RAW(sub_8259B090) {
  if (deko3d_nfsmw::Activo())
    deko3d_nfsmw::EscrituraSinMascara(0x8259B090);
  __imp__sub_8259B090(ctx, base);
}
REX_EXTERN(__imp__sub_8259B1C8);
REX_HOOK_RAW(sub_8259B1C8) {
  if (deko3d_nfsmw::Activo())
    deko3d_nfsmw::EscrituraSinMascara(0x8259B1C8);
  __imp__sub_8259B1C8(ctx, base);
}
