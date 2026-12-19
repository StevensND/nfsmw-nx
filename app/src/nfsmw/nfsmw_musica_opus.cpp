//nfsmw - Opus for the music. The music (ZZDATA7.BIN, the 3,257 EA SCHl streams of MW_Music.mus in EA-XA v2) plays from
// Opus without touching anything else in the sound engine: one hook in its EA-XA decoder, sub_82618D60.
//
// The files (tools/eaxa_opus_pack.cpp):
//  - ZZDATA7.BIN (in the installation, ZZDATA7.BIN.lz4b): the same size and the same bytes as the original except the
//    compressed EA-XA frames of the stereo streams. In each block and channel, the first compressed frame (and the first
//    after a raw one) is a full mark: A5 'O' 'X' channel, frame u32be, check u32be (frame ^ 0x4F584541 ^ channel),
//    0 0 0 0 1; the others, a continuation mark: A6 and 14 zeros. A real frame starts with (filter << 4) | shift with
//    the filter from 0 to 3: never with A5 or A6. Raw frames (0xEE, 61 bytes) are still raw, with the Opus samples.
//  - ZZDATA7.PCM.opcm: the ZZDATA7.PCM this hook reads, the music in 16-bit stereo PCM at 44.1 kHz, stream after
//    stream, stored as Opus (sdk/include/rex/filesystem/opus_pcm.h). The SDK's reader decodes and resamples it as it
//    is read (with its 320 ms lead-in after a jump): this file has nothing of Opus.
//
// sub_82618D60 (r3 = a channel's state): +0 samples left (28 fewer a frame; it goes on while > 0), +4 h1 and +8 h2 in
// float, +12 the input pointer, +16 the output one (float). On entry it copies h2 and h1 to output[-2] and output[-1].
// A compressed frame: 28 samples, input + 15, and at its end h2 = output[-2], h1 = output[-1]. A raw one
// (sub_82618AE8): h1 and h2 from its bytes, 28 16-bit samples, input + 61.
//
// Without a mark in the call's first compressed frame, the original as it is (the stock ZZDATA7, the streams that are not
// stereo, any other sound that uses this decoder). With a mark, this hook does the same as the original with the samples
// of ZZDATA7.PCM. A real compressed frame in the middle of a marked call (the tool does not write any) is decoded here
// as the game does (its tables of 0x828F2914, 0x828F2924 and 0x828F2958, with fused multiply-adds).
//
// nfsmw_musica_opus = false: always the original (with the stock ZZDATA7). With the replacement installed and the key at
// false the music would be noise: the replacement and the hook go together.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>

#include "nfsmw_audio_nativo.h"

REXCVAR_DEFINE_BOOL(nfsmw_musica_opus, true, "NFSMW",
                    "Musica desde Opus (paso 8): con el ZZDATA7 sustituto y ZZDATA7.PCM.opcm de la instalacion, el "
                    "descodificador EA-XA de la musica lee las muestras del Opus. Sin esos ficheros no cambia nada. "
                    "false: la original siempre (solo con el ZZDATA7 de serie)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82618D60);

namespace {

using nfsmw::audio_nativo::EscribirFloat;
using nfsmw::audio_nativo::Leer32;
using nfsmw::audio_nativo::LeerFloat;

constexpr uint8_t kMarca = 0xA5, kSigue = 0xA6, kEnBruto = 0xEE;
constexpr uint32_t kFirma = 0x4F584541u;
// The tables of the game's decoder: c1 and c2 by filter, and each nibble's value by shift.
constexpr uint32_t kTablaC1 = 0x828F2914u, kTablaC2 = 0x828F2924u, kTablaNibbles = 0x828F2958u;
// What is read of ZZDATA7.PCM at once: a block (8,820 samples) and one frame more, both channels.
constexpr uint32_t kTrozo = 8820 + 28;
// An area a stereo pair: a 4-channel track uses two (its channels 0-1 and 2-3 are two streams of ZZDATA7.PCM), and in
// a cross-fade between two of them four play; twice that so nothing has to be read again (some 280 KB).
constexpr int kTrozos = 8;

uint8_t Byte(uint8_t* base, uint32_t dir) { return *nfsmw::audio_nativo::Dir(base, dir); }
int16_t Be16(uint8_t* base, uint32_t dir) { return int16_t((Byte(base, dir) << 8) | Byte(base, dir + 1)); }
uint32_t Be32(uint8_t* base, uint32_t dir) {
  return (uint32_t(Byte(base, dir)) << 24) | (uint32_t(Byte(base, dir + 1)) << 16) |
         (uint32_t(Byte(base, dir + 2)) << 8) | Byte(base, dir + 3);
}

struct Pcm {
  std::mutex cerrojo;
  rex::filesystem::File* fichero = nullptr;
  bool intentado = false;
  uint64_t fotogramas = 0;
  struct Trozo {
    uint64_t inicio = UINT64_MAX;  // the first frame
    uint32_t cuantos = 0;
    uint64_t uso = 0;
    std::vector<int16_t> muestras;  // L R
  };
  std::array<Trozo, kTrozos> trozos;
  uint64_t reloj = 0;
  // Figures for the report.
  uint64_t lecturas = 0, tramas = 0, perdidas = 0;
};
Pcm g_pcm;

bool Abrir() {
  if (g_pcm.intentado) return g_pcm.fichero != nullptr;
  g_pcm.intentado = true;
  for (const char* ruta : {"game:\\NFS\\ZZDATA7.PCM", "D:\\NFS\\ZZDATA7.PCM"}) {
    rex::filesystem::FileAction accion;
    rex::filesystem::File* f = nullptr;
    const auto estado = REX_KERNEL_FS()->OpenFile(nullptr, ruta, rex::filesystem::FileDisposition::kOpen,
                                                  rex::filesystem::FileAccess::kGenericRead, false, true, &f, &accion);
    if (estado == 0 && f) {
      g_pcm.fichero = f;
      g_pcm.fotogramas = f->entry()->size() / 4;
      REXLOG_INFO("[musica_opus] {} abierto: {} fotogramas ({:.0f} min de musica)", ruta, g_pcm.fotogramas,
                  double(g_pcm.fotogramas) / 44100.0 / 60.0);
      return true;
    }
  }
  REXLOG_ERROR("[musica_opus] ZZDATA7 lleva marcas pero no se puede abrir ZZDATA7.PCM: la musica sonara en silencio");
  return false;
}

// The sample of channel `canal` of frame `fotograma` of ZZDATA7.PCM (0 outside it or without the file). With
// g_pcm.cerrojo held.
int16_t Muestra(uint64_t fotograma, int canal) {
  if (!Abrir() || fotograma >= g_pcm.fotogramas) return 0;
  ++g_pcm.reloj;
  for (auto& t : g_pcm.trozos) {
    if (fotograma >= t.inicio && fotograma < t.inicio + t.cuantos) {
      t.uso = g_pcm.reloj;
      return t.muestras[size_t(fotograma - t.inicio) * 2 + canal];
    }
  }
  auto& t = *std::min_element(g_pcm.trozos.begin(), g_pcm.trozos.end(),
                              [](const auto& a, const auto& b) { return a.uso < b.uso; });
  t.inicio = fotograma;
  t.cuantos = uint32_t(std::min<uint64_t>(kTrozo, g_pcm.fotogramas - fotograma));
  t.muestras.resize(size_t(t.cuantos) * 2);
  t.uso = g_pcm.reloj;
  size_t leidos = 0;
  const auto estado = g_pcm.fichero->ReadSync(
      std::span<uint8_t>(reinterpret_cast<uint8_t*>(t.muestras.data()), size_t(t.cuantos) * 4), size_t(fotograma * 4),
      &leidos);
  ++g_pcm.lecturas;
  if (estado != 0 || leidos != size_t(t.cuantos) * 4) {
    t.inicio = UINT64_MAX;
    t.cuantos = 0;
    ++g_pcm.perdidas;
    return 0;
  }
  // ZZDATA7.PCM is little-endian, like the Switch and the PC.
  return t.muestras[canal];
}

// The full 15-byte mark at `dir`: its frame and its channel.
bool MarcaCompleta(uint8_t* base, uint32_t dir, uint32_t* fotograma, int* canal) {
  if (Byte(base, dir) != kMarca || Byte(base, dir + 1) != 'O' || Byte(base, dir + 2) != 'X') return false;
  const uint32_t c = Byte(base, dir + 3), f = Be32(base, dir + 4), comprobacion = Be32(base, dir + 8);
  if (c > 1 || comprobacion != (f ^ kFirma ^ c)) return false;
  *fotograma = f;
  *canal = int(c);
  return true;
}

// The ZZDATA7.PCM frame of the marked frame at `dir`: backwards in steps of 15 bytes to the full mark (the tool puts
// one at the start of each block and channel and after each raw frame: a 61-byte one never has to be crossed). False
// if none shows up within a block of frames.
bool Posicion(uint8_t* base, uint32_t dir, uint64_t* fotograma, int* canal) {
  for (uint32_t pasos = 0; pasos <= 320; ++pasos) {
    const uint32_t d = dir - pasos * 15;
    const uint8_t b = Byte(base, d);
    uint32_t f = 0;
    if (b == kMarca && MarcaCompleta(base, d, &f, canal)) {
      *fotograma = uint64_t(f) + uint64_t(pasos) * 28;
      return true;
    }
    if (b != kSigue) return false;
  }
  return false;
}

std::atomic<uint64_t> g_llamadas_marcadas{0}, g_llamadas_originales{0};

}  // namespace

REX_HOOK_RAW(sub_82618D60) {
  static const bool activa = REXCVAR_GET(nfsmw_musica_opus);
  const uint32_t estado = ctx.r3.u32;
  if (!activa) {
    __imp__sub_82618D60(ctx, base);
    return;
  }
  // Does the call's first compressed frame carry a mark? (Raw frames before it are skipped.)
  int32_t quedan = int32_t(Leer32(base, estado + 0));
  uint32_t entrada = Leer32(base, estado + 12);
  bool marcada = false;
  for (int32_t q = quedan, n = 0; q > 0 && n < 8; q -= 28, ++n) {
    const uint8_t b = Byte(base, entrada);
    if (b == kEnBruto) {
      entrada += 61;
      continue;
    }
    marcada = b == kMarca || b == kSigue;
    break;
  }
  if (!marcada) {
    g_llamadas_originales.fetch_add(1, std::memory_order_relaxed);
    __imp__sub_82618D60(ctx, base);
    return;
  }
  g_llamadas_marcadas.fetch_add(1, std::memory_order_relaxed);

  entrada = Leer32(base, estado + 12);
  uint32_t salida = Leer32(base, estado + 16);
  EscribirFloat(base, salida - 8, LeerFloat(base, estado + 8));
  EscribirFloat(base, salida - 4, LeerFloat(base, estado + 4));
  std::lock_guard<std::mutex> cerrojo(g_pcm.cerrojo);
  while (quedan > 0) {
    const uint8_t b = Byte(base, entrada);
    quedan -= 28;
    if (b == kEnBruto) {  // sub_82618AE8
      EscribirFloat(base, estado + 4, float(Be16(base, entrada + 1)));
      EscribirFloat(base, estado + 8, float(Be16(base, entrada + 3)));
      for (uint32_t i = 0; i < 28; ++i) EscribirFloat(base, salida + 4 * i, float(Be16(base, entrada + 5 + 2 * i)));
      entrada += 61;
      salida += 112;
      continue;
    }
    if (b == kMarca || b == kSigue) {
      uint64_t fotograma = 0;
      int canal = 0;
      if (Posicion(base, entrada, &fotograma, &canal)) {
        for (uint32_t i = 0; i < 28; ++i) EscribirFloat(base, salida + 4 * i, float(Muestra(fotograma + i, canal)));
      } else {
        for (uint32_t i = 0; i < 28; ++i) EscribirFloat(base, salida + 4 * i, 0.0f);
        ++g_pcm.perdidas;
      }
      ++g_pcm.tramas;
    } else {  // a real frame: as the game
      const uint32_t filtro = b >> 4, desplazamiento = b & 0xF;
      const float c1 = LeerFloat(base, kTablaC1 + 4 * filtro), c2 = LeerFloat(base, kTablaC2 + 4 * filtro);
      float h2 = LeerFloat(base, salida - 8), h1 = LeerFloat(base, salida - 4);
      for (uint32_t i = 0; i < 28; ++i) {
        const uint32_t nibble = (Byte(base, entrada + 1 + i / 2) >> ((i & 1) ? 0 : 4)) & 0xF;
        const float t = LeerFloat(base, kTablaNibbles + 4 * (16 * desplazamiento + nibble));
        const float s = std::fma(h1, c1, std::fma(h2, c2, t));
        EscribirFloat(base, salida + 4 * i, s);
        h2 = h1;
        h1 = s;
      }
    }
    entrada += 15;
    salida += 112;
    EscribirFloat(base, estado + 8, LeerFloat(base, salida - 8));
    EscribirFloat(base, estado + 4, LeerFloat(base, salida - 4));
  }
  // What the original leaves: the samples left (<= 0), the pointers moved on.
  nfsmw::audio_nativo::Escribir32(base, estado + 0, uint32_t(quedan));
  nfsmw::audio_nativo::Escribir32(base, estado + 12, entrada);
  nfsmw::audio_nativo::Escribir32(base, estado + 16, salida);
  // One line every 2^n marked calls, for the log.
  const uint64_t n = g_llamadas_marcadas.load(std::memory_order_relaxed);
  if ((n & (n - 1)) == 0 && n >= 64) {
    REXLOG_INFO("[musica_opus] {} llamadas desde Opus ({} con la original); {} tramas, {} lecturas de ZZDATA7.PCM, {} "
                "perdidas", n, g_llamadas_originales.load(std::memory_order_relaxed), g_pcm.tramas, g_pcm.lecturas,
                g_pcm.perdidas);
  }
}
