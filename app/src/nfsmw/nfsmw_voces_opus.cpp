// nfsmw-nx: the voices (ZZDATA9) from Opus, as the music
// (nfsmw_musica_opus.cpp). The voices are EA MicroTalk; sub_82618788 is the decoder's "give me N samples" (r3 = its
// 3,432-byte state, r4 = the address of the output pointer, which it does not move, r5 = how many; it returns
// min(r5, +3412) floats in 16-bit units and takes them off +3412; docs/nfsmw-ultimate-notes.md, «Voces a Opus»).
//
// The voices from Opus (nfsmw_voces_opus, on): tools/microtalk_opus_pack.cpp makes a stand-in ZZDATA9.BIN whose
// decoded streams' chunks (each SCDl block from data + 1, what sub_826186B8 opens) start with a tag,
// A5 'O' 'V' 0 frame:u32be check:u32be (frame ^ 0x4F564F43), and ZZDATA9.PCM(.opcm): those streams' samples, mono
// 16-bit, one after another. A call whose chunk (+3400: the chunk's start while none of it was decoded, which never
// happens to a tagged one) starts with the tag gives min(r5, +3412) samples of ZZDATA9.PCM from the tag's frame plus
// the chunk's samples already given (+3416 / 4 - +3412), as the original: floats in 16-bit units at *r4 (not moved),
// +3412 lowered, the count in r3. Anything else (the 97 stereo streams, the banks of the RAM paths) goes to the original.
//
// And the check of tools/microtalk_decode.cpp against the game: nfsmw_audio_volcado_voces (a PC diagnostic, empty =
// off) dumps what the game decodes, and tools/microtalk_compare.py compares it with the tool. Per call, one record
// (little-endian): the first 32 bytes of the call's chunk (the pointer sub_826186B8 opened it with: +3400 before any
// frame of it is decoded), the chunk's samples given before this call (u32), how many this call gave (u32) and those
// samples (float32).
//
// A new REX_HOOK_RAW: tools/post_codegen.py must run again after a fresh codegen (tools/direct_calls.py and the hot
// copies), or the generated code calls __imp__sub_82618788 directly.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>

#include "nfsmw_audio_nativo.h"

REXCVAR_DEFINE_BOOL(nfsmw_voces_opus, true, "NFSMW",
                    "Voces desde Opus: con el ZZDATA9 sustituto (marcas) y ZZDATA9.PCM.opcm, las voces salen del Opus; "
                    "sin marcas, el descodificador MicroTalk del juego")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_STRING(nfsmw_audio_volcado_voces, "", "NFSMW",
                      "Diagnostico (PC): fichero donde se vuelca lo que descodifica sub_82618788 (MicroTalk, las voces) "
                      "para comprobar tools/microtalk_decode.cpp; vacio = apagado")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82618788);

namespace {

using nfsmw::audio_nativo::Dir;
using nfsmw::audio_nativo::Escribir32;
using nfsmw::audio_nativo::EscribirFloat;
using nfsmw::audio_nativo::Leer32;
using nfsmw::audio_nativo::LeerFloat;

bool Valida(uint32_t dir) {
  return (dir >= 0x40000000u && dir < 0x90000000u) || (dir >= 0xA0000000u && dir < 0xC0000000u);
}

constexpr uint32_t kFirma = 0x4F564F43u;
// What is read of ZZDATA9.PCM at once: some 0.5 s at 36 kHz; several voices can sound at a time.
constexpr uint32_t kTrozo = 18000;
constexpr int kTrozos = 8;

struct Pcm {
  std::mutex cerrojo;
  rex::filesystem::File* fichero = nullptr;
  bool intentado = false;
  uint64_t muestras = 0;
  struct Trozo {
    uint64_t inicio = UINT64_MAX;
    uint32_t cuantos = 0;
    uint64_t uso = 0;
    std::vector<int16_t> datos;
  };
  std::array<Trozo, kTrozos> trozos;
  uint64_t reloj = 0;
  uint64_t llamadas = 0, originales = 0, lecturas = 0, perdidas = 0;
};
Pcm g_pcm;

bool Abrir() {
  if (g_pcm.intentado) return g_pcm.fichero != nullptr;
  g_pcm.intentado = true;
  for (const char* ruta : {"game:\\NFS\\ZZDATA9.PCM", "D:\\NFS\\ZZDATA9.PCM"}) {
    rex::filesystem::FileAction accion;
    rex::filesystem::File* f = nullptr;
    const auto estado = REX_KERNEL_FS()->OpenFile(nullptr, ruta, rex::filesystem::FileDisposition::kOpen,
                                                  rex::filesystem::FileAccess::kGenericRead, false, true, &f, &accion);
    if (estado == 0 && f) {
      g_pcm.fichero = f;
      g_pcm.muestras = f->entry()->size() / 2;
      REXLOG_INFO("[voces_opus] {} abierto: {} muestras ({:.0f} min de voces)", ruta, g_pcm.muestras,
                  double(g_pcm.muestras) / 36000.0 / 60.0);
      return true;
    }
  }
  REXLOG_ERROR("[voces_opus] ZZDATA9 lleva marcas pero no se puede abrir ZZDATA9.PCM: las voces sonaran en silencio");
  return false;
}

// Sample `i` of ZZDATA9.PCM (0 outside it or without the file). With g_pcm.cerrojo held.
int16_t Muestra(uint64_t i) {
  if (!Abrir() || i >= g_pcm.muestras) return 0;
  ++g_pcm.reloj;
  for (auto& t : g_pcm.trozos) {
    if (i >= t.inicio && i < t.inicio + t.cuantos) {
      t.uso = g_pcm.reloj;
      return t.datos[size_t(i - t.inicio)];
    }
  }
  auto& t = *std::min_element(g_pcm.trozos.begin(), g_pcm.trozos.end(),
                              [](const auto& a, const auto& b) { return a.uso < b.uso; });
  t.inicio = i;
  t.cuantos = uint32_t(std::min<uint64_t>(kTrozo, g_pcm.muestras - i));
  t.datos.resize(t.cuantos);
  t.uso = g_pcm.reloj;
  size_t leidos = 0;
  const auto estado = g_pcm.fichero->ReadSync(
      std::span<uint8_t>(reinterpret_cast<uint8_t*>(t.datos.data()), size_t(t.cuantos) * 2), size_t(i * 2), &leidos);
  ++g_pcm.lecturas;
  if (estado != 0 || leidos != size_t(t.cuantos) * 2) {
    t.inicio = UINT64_MAX;
    t.cuantos = 0;
    ++g_pcm.perdidas;
    return 0;
  }
  // ZZDATA9.PCM is little-endian, like the Switch and the PC.
  return t.datos[0];
}

// The chunk's mark at `dir`: its ZZDATA9.PCM sample.
bool Marca(uint8_t* base, uint32_t dir, uint32_t* muestra) {
  const uint8_t* p = Dir(base, dir);
  if (p[0] != 0xA5 || p[1] != 'O' || p[2] != 'V' || p[3] != 0) return false;
  const uint32_t f = Leer32(base, dir + 4), comprobacion = Leer32(base, dir + 8);
  if (comprobacion != (f ^ kFirma)) return false;
  *muestra = f;
  return true;
}

// true: Opus attended to the call.
bool DesdeOpus(PPCContext& ctx, uint8_t* base) {
  const uint32_t estado = ctx.r3.u32;
  const uint32_t trozo = Leer32(base, estado + 3400);
  uint32_t inicio = 0;
  if (!Valida(trozo) || !Marca(base, trozo, &inicio)) return false;
  const uint32_t quedan = Leer32(base, estado + 3412), total = Leer32(base, estado + 3416) / 4;
  const uint32_t n = std::min(ctx.r5.u32, quedan);
  const uint32_t puntero = ctx.r4.u32;
  const uint32_t salida = Valida(puntero) ? Leer32(base, puntero) : 0;
  if (n && !Valida(salida)) return false;
  const uint64_t desde = uint64_t(inicio) + (total >= quedan ? total - quedan : 0);
  uint64_t informe = 0;
  {
    std::lock_guard<std::mutex> cerrojo(g_pcm.cerrojo);
    for (uint32_t i = 0; i < n; ++i) EscribirFloat(base, salida + 4 * i, float(Muestra(desde + i)));
    informe = ++g_pcm.llamadas;
  }
  Escribir32(base, estado + 3412, quedan - n);
  ctx.r3.u64 = n;
  if ((informe & (informe - 1)) == 0 && informe >= 64) {
    REXLOG_INFO("[voces_opus] {} llamadas desde Opus ({} con la original); {} lecturas de ZZDATA9.PCM, {} perdidas",
                informe, g_pcm.originales, g_pcm.lecturas, g_pcm.perdidas);
  }
  return true;
}

std::mutex g_cerrojo;
std::FILE* g_volcado = nullptr;
bool g_intentado = false;
std::unordered_map<uint32_t, uint32_t> g_trozo;  // state -> beginning of its chunk

void Volcar(PPCContext& ctx, uint8_t* base) {
  const uint32_t estado = ctx.r3.u32;
  const uint32_t puntero = ctx.r4.u32;
  const uint32_t salida = Valida(puntero) ? Leer32(base, puntero) : 0;
  const uint32_t quedan = Leer32(base, estado + 3412), total = Leer32(base, estado + 3416) / 4;
  std::lock_guard<std::mutex> cerrojo(g_cerrojo);
  // A chunk just opened (nothing given yet): +3400 is still the pointer it was opened with.
  if (quedan && quedan == total) g_trozo[estado] = Leer32(base, estado + 3400);
  const auto it = g_trozo.find(estado);
  const uint32_t trozo = it != g_trozo.end() ? it->second : 0;
  const uint32_t dadas = total >= quedan ? total - quedan : 0;
  __imp__sub_82618788(ctx, base);
  const uint32_t n = ctx.r3.u32;
  if (!g_intentado) {
    g_intentado = true;
    g_volcado = std::fopen(REXCVAR_GET(nfsmw_audio_volcado_voces).c_str(), "wb");
    REXLOG_INFO("[voces] volcado de sub_82618788 en {}: {}", REXCVAR_GET(nfsmw_audio_volcado_voces),
                g_volcado ? "abierto" : "no se puede abrir");
  }
  if (!g_volcado || !n || n > 65536 || !Valida(trozo) || !Valida(salida)) return;
  uint8_t cabeza[32];
  for (int i = 0; i < 32; ++i) cabeza[i] = *Dir(base, trozo + i);
  std::vector<float> muestras(n);
  for (uint32_t i = 0; i < n; ++i) muestras[i] = LeerFloat(base, salida + i * 4);
  std::fwrite(cabeza, 1, 32, g_volcado);
  std::fwrite(&dadas, 4, 1, g_volcado);
  std::fwrite(&n, 4, 1, g_volcado);
  std::fwrite(muestras.data(), 4, n, g_volcado);
  std::fflush(g_volcado);
}

}  // namespace

REX_HOOK_RAW(sub_82618788) {
  if (static const bool volcar = !REXCVAR_GET(nfsmw_audio_volcado_voces).empty(); volcar) {
    Volcar(ctx, base);
    return;
  }
  if (static const bool opus = REXCVAR_GET(nfsmw_voces_opus); opus && DesdeOpus(ctx, base)) return;
  ++g_pcm.originales;  // for the report only: no lock
  __imp__sub_82618788(ctx, base);
}
