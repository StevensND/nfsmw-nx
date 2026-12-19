/*
 * THE GAME'S JDLZ DECOMPRESSOR (sub_823BD6C0): MEASUREMENT AND NATIVE VERSION.
 *
 * The header is EA's JDLZ: word 0x5A4C444A, byte 4 = 2 (version), +8 = decompressed bytes, +12 = compressed bytes;
 * r3 = source, r4 = destination. The generated code takes 1.2 s of it at the start, and in a race 200-400 ms every
 * 10 s with peaks of 17-45 ms a call: it reads and writes each byte through a volatile pointer.
 *
 * NATIVE VERSION. An exact transcription of the original: the same order of reads and writes, the matches' copies in
 * the same direction (memcpy only when the source is whole before the destination) and the same registers on return
 * (r3-r11), including the two zero u64 the original leaves below r1. It does not check the end of the destination in
 * the matches either, as the original.
 *
 * A GUARD THAT CHECKS ITSELF. The first kComprobarPrimeras valid calls, and then 1 of every kComprobarUnaDeCada, go
 * through both: first the original, its output bytes and registers are kept, and then the native one over the same
 * memory. If anything differs, the original's bytes and registers stay, REXLOG_ERROR with the DIFERENCIA, and the
 * native one is off for the session. Not checked: calls whose source overlaps the output (the second pass would read
 * overwritten data) and those at high addresses (physical, with another offset on Windows).
 *
 * The header is read as the original does (signature and then version 2) before the sizes are looked at, and the
 * counters go under a short lock so a report's calls, bytes and time belong to the same calls.
 */
#include "nfsmw_store_cards.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "nfsmw_audio_nativo.h"

REXCVAR_DEFINE_BOOL(nfsmw_jdlz_nativo, true, "NFSMW",
                    "Descompresor JDLZ (sub_823BD6C0) en nativo, con guardia contra la original");

using nfsmw::audio_nativo::Dir;
using nfsmw::audio_nativo::Leer32;

namespace {
using Reloj = std::chrono::steady_clock;

constexpr uint64_t kComprobarPrimeras = 64;
constexpr uint64_t kComprobarUnaDeCada = 512;

struct Medida {
  uint64_t llamadas = 0;
  uint64_t rechazadas = 0;  // no JDLZ signature or another version: the original returns 0
  uint64_t nativas = 0;
  uint64_t comprobadas = 0;
  uint64_t bytes_salida = 0;
  uint64_t bytes_entrada = 0;
  uint64_t ns = 0;
  uint64_t peor_ns = 0;
};

std::mutex g_cerrojo;
Medida g_medida;
Reloj::time_point g_desde = Reloj::now();
std::atomic<bool> g_nativa_apagada{false};
std::atomic<uint64_t> g_validas{0};
std::atomic<uint64_t> g_comprobadas_total{0};

void Anotar(bool valida, bool nativa, bool comprobada, uint32_t salida, uint32_t entrada, uint64_t ns) {
  Medida informe;
  double segundos = 0.0;
  {
    std::lock_guard<std::mutex> guard(g_cerrojo);
    ++g_medida.llamadas;
    g_medida.rechazadas += valida ? 0 : 1;
    g_medida.nativas += nativa ? 1 : 0;
    g_medida.comprobadas += comprobada ? 1 : 0;
    g_medida.bytes_salida += salida;
    g_medida.bytes_entrada += entrada;
    g_medida.ns += ns;
    g_medida.peor_ns = std::max(g_medida.peor_ns, ns);
    const auto ahora = Reloj::now();
    if (ahora - g_desde < std::chrono::seconds(10)) {
      return;
    }
    segundos = std::chrono::duration<double>(ahora - g_desde).count();
    informe = g_medida;
    g_medida = {};
    g_desde = ahora;
  }
  REXLOG_INFO("[jdlz] {:.1f} s: {} llamadas ({} rechazadas; {} en nativo, {} comprobadas contra la original), {:.1f} MB "
              "-> {:.1f} MB, {:.1f} ms en total ({:.1f} MB/s), peor {:.1f} ms{}",
              segundos, informe.llamadas, informe.rechazadas, informe.nativas, informe.comprobadas,
              double(informe.bytes_entrada) / 1048576.0, double(informe.bytes_salida) / 1048576.0,
              double(informe.ns) / 1e6,
              informe.ns ? double(informe.bytes_salida) / 1048576.0 / (double(informe.ns) / 1e9) : 0.0,
              double(informe.peor_ns) / 1e6,
              g_nativa_apagada.load(std::memory_order_relaxed) ? " (nativa APAGADA)" : "");
}

// Registers the original leaves on return (r3-r11); it does not touch the rest.
struct Registros {
  uint64_t r3, r4, r5, r6, r7, r8, r9, r10, r11;
  bool operator==(const Registros& o) const {
    return r3 == o.r3 && r4 == o.r4 && r5 == o.r5 && r6 == o.r6 && r7 == o.r7 && r8 == o.r8 && r9 == o.r9 &&
           r10 == o.r10 && r11 == o.r11;
  }
};

Registros Leer(const PPCContext& ctx) {
  return {ctx.r3.u64, ctx.r4.u64, ctx.r5.u64, ctx.r6.u64, ctx.r7.u64,
          ctx.r8.u64, ctx.r9.u64, ctx.r10.u64, ctx.r11.u64};
}

void Escribir(PPCContext& ctx, const Registros& r) {
  ctx.r3.u64 = r.r3;
  ctx.r4.u64 = r.r4;
  ctx.r5.u64 = r.r5;
  ctx.r6.u64 = r.r6;
  ctx.r7.u64 = r.r7;
  ctx.r8.u64 = r.r8;
  ctx.r9.u64 = r.r9;
  ctx.r10.u64 = r.r10;
  ctx.r11.u64 = r.r11;
}

inline int64_t S16(uint64_t v) { return int64_t(int16_t(uint16_t(v))); }

/*
 * The original, line by line, with the registers in local variables. Only for valid headers (signature and version
 * 2, checked by the caller). The 64-bit registers are carried as in the generated code.
 */
void DescomprimirNativo(PPCContext& ctx, uint8_t* base) {
  const uint32_t origen = ctx.r3.u32;
  // The original saves its local r30 and r31 (zero) below r1 ON ENTRY, before it reads the header; if the destination
  // falls there, its literals end up over those zeros.
  std::memset(Dir(base, ctx.r1.u32 - 16), 0, 16);
  NFSMW_STORE_CARDS_HOST(Dir(base, ctx.r1.u32 - 16), 16);
  uint64_t r8 = ctx.r4.u64;
  uint64_t r11 = uint64_t(ctx.r3.s64 + 16);
  const uint32_t salida = Leer32(base, origen + 8);
  uint64_t r10 = Leer32(base, origen + 12);
  uint64_t r6 = int64_t(r10) + -18;
  uint64_t r5 = *Dir(base, uint32_t(r11) + 0);
  uint64_t r9 = *Dir(base, uint32_t(r11) + 1);
  r11 = r11 + 2;
  r10 = salida;
  uint64_t r4 = r5 | 256;
  r5 = r9 | 256;
  const uint64_t r3_fin = r8 + r10;  // ctx.r3: end of the destination
  uint64_t r7 = 0x2;                 // the version byte (loaded before; if untouched it stays so)
  if (int32_t(r6) != 0) {
    for (;;) {
      r10 = r4 & 0x1;
      if (int32_t(r10) != 0) {
        const uint64_t b0 = *Dir(base, uint32_t(r11) + 0);
        const uint64_t b1 = *Dir(base, uint32_t(r11) + 1);
        uint64_t largo;
        uint64_t desde;
        if (int32_t(r5 & 0x1) != 0) {
          largo = (((b0 << 4) & 0xFFFFFF00u) | b1) + 3;
          desde = r8 - ((b0 & 0xF) + 1);
        } else {
          largo = (b0 & 0x1F) + 3;
          desde = r8 - ((((b0 << 3) & 0xFFFFFF00u) | b1) + 17);
        }
        // do { out[i] = src[i]; } while (++i < length), in the same direction as the original.
        const uint32_t d = uint32_t(r8);
        const uint32_t s = uint32_t(desde);
        const uint32_t n = uint32_t(largo);
        if (uint32_t(d - s) >= n) {
          std::memcpy(Dir(base, d), Dir(base, s), n);  // the source is whole before: they do not overlap
          NFSMW_STORE_CARDS_HOST(Dir(base, d), n);
        } else {
          uint8_t* o = Dir(base, d);
          const uint8_t* i = Dir(base, s);
          for (uint32_t k = 0; k < n; ++k) {
            o[k] = i[k];
          }
          NFSMW_STORE_CARDS_HOST(o, n);
        }
        r10 = n;  // the copy's counter on exit
        r9 = largo;
        r7 = desde;
        r5 = uint64_t(S16(r5) >> 1);
        r11 = r11 + 2;
        r6 = r6 + -2;
        r8 = r9 + r8;
      } else {
        if (uint32_t(r8) < uint32_t(r3_fin)) {
          r10 = *Dir(base, uint32_t(r11) + 0);
          r11 = r11 + 1;
          *Dir(base, uint32_t(r8) + 0) = uint8_t(r10);
          NFSMW_STORE_CARDS_GUEST(uint32_t(r8), 1);
          r8 = r8 + 1;
        }
        r6 = r6 + -1;
      }
      r9 = uint64_t(S16(r4));
      r4 = uint64_t(int64_t(int32_t(uint32_t(r9))) >> 1);
      r7 = uint64_t(S16(r4));
      if (int32_t(r7) == 1) {
        r4 = *Dir(base, uint32_t(r11) + 0);
        r6 = r6 + -1;
        r11 = r11 + 1;
        r4 = r4 | 256;
      }
      r10 = uint64_t(S16(r5));
      if (int32_t(r10) == 1) {
        r9 = *Dir(base, uint32_t(r11) + 0);
        r6 = r6 + -1;
        r11 = r11 + 1;
        r5 = r9 | 256;
      }
      if (int32_t(r6) == 0) {
        break;
      }
    }
  }
  // The original returns lwz r3,0(r31) with r31 = source+8, READ AGAIN at the end (if the output overwrites the
  // header, it is not the size of the beginning).
  ctx.r3.u64 = Leer32(base, origen + 8);
  ctx.r4.u64 = r4;
  ctx.r5.u64 = r5;
  ctx.r6.u64 = r6;
  ctx.r7.u64 = r7;
  ctx.r8.u64 = r8;
  ctx.r9.u64 = r9;
  ctx.r10.u64 = r10;
  ctx.r11.u64 = r11;
}
}  // namespace

REX_EXTERN(__imp__sub_823BD6C0);
REX_HOOK_RAW(sub_823BD6C0) {
  const uint32_t origen = ctx.r3.u32;
  const uint32_t destino = ctx.r4.u32;
  // As the original: the signature, and only if it matches the version byte (+4); the sizes only with version 2.
  const bool firma = origen && Leer32(base, origen) == 0x5A4C444Au;
  const bool valida = firma && *Dir(base, origen + 4) == 2;
  const uint32_t salida = valida ? Leer32(base, origen + 8) : 0;
  const uint32_t entrada = valida ? Leer32(base, origen + 12) : 0;
  const auto antes = Reloj::now();
  // High (physical) addresses or absurd sizes: always the original. ALWAYS the original too (not only in the checked
  // ones) if the input overlaps the output (with 64 KB of slack: the matches do not look at the end) or the 16 bytes
  // zeroed below r1.
  const uint32_t pila = ctx.r1.u32 - 16;
  const bool solapada = uint64_t(origen) < uint64_t(destino) + salida + 0x10000 &&
                        uint64_t(destino) < uint64_t(origen) + entrada;
  const bool pila_encima = uint64_t(origen) < uint64_t(pila) + 16 && uint64_t(pila) < uint64_t(origen) + entrada;
  const bool normal = valida && !solapada && !pila_encima && origen < 0xE0000000u && destino < 0xE0000000u &&
                      uint64_t(destino) + salida + 0x10000 < 0xE0000000u &&
                      uint64_t(origen) + entrada < 0xE0000000u && entrada >= 18;
  bool nativa = false;
  bool comprobada = false;
  if (!normal || !REXCVAR_GET(nfsmw_jdlz_nativo) || g_nativa_apagada.load(std::memory_order_relaxed)) {
    __imp__sub_823BD6C0(ctx, base);
  } else {
    const uint64_t n = g_validas.fetch_add(1, std::memory_order_relaxed) + 1;
    const bool comprobar = n <= kComprobarPrimeras || n % kComprobarUnaDeCada == 0;
    if (!comprobar) {
      DescomprimirNativo(ctx, base);
      nativa = true;
    } else {
      const PPCContext entrada_ctx = ctx;
      __imp__sub_823BD6C0(ctx, base);
      const Registros original = Leer(ctx);
      const uint32_t escrito = uint32_t(ctx.r8.u32 - destino);  // the output is contiguous from the destination
      // The source overlaps the output: the second pass would read what was written. The original stays.
      const bool solapa = uint64_t(origen) < uint64_t(destino) + escrito && uint64_t(destino) < uint64_t(origen) + entrada;
      if (!solapa && escrito <= salida + 0x10000) {
        // The original's output and what is left of its last byte's page (mapped, because the original wrote to it):
        // if the native version went past the end, that is restored too.
        const uint32_t fin_pagina = uint32_t(((uint64_t(destino) + escrito + 0xFFF) & ~uint64_t(0xFFF)) - destino);
        const uint32_t guardado = escrito ? std::max(escrito, fin_pagina) : 0;
        std::vector<uint8_t> bytes_original(Dir(base, destino), Dir(base, destino) + guardado);
        PPCContext nativo_ctx = entrada_ctx;
        DescomprimirNativo(nativo_ctx, base);
        const Registros nuevos = Leer(nativo_ctx);
        const bool iguales = nuevos == original &&
                             std::memcmp(bytes_original.data(), Dir(base, destino), guardado) == 0;
        comprobada = true;
        const uint64_t total = g_comprobadas_total.fetch_add(1, std::memory_order_relaxed) + 1;
        if (!iguales) {
          std::memcpy(Dir(base, destino), bytes_original.data(), guardado);  // the original wins
          NFSMW_STORE_CARDS_HOST(Dir(base, destino), guardado);
          Escribir(ctx, original);
          g_nativa_apagada.store(true, std::memory_order_relaxed);
          REXLOG_ERROR("[jdlz] nativa APAGADA: DIFERENCIA con la original en {} bytes ({} -> {}): registros {}, r3 "
                       "{:08X}/{:08X} r8 {:08X}/{:08X} r11 {:08X}/{:08X}",
                       escrito, entrada, salida, nuevos == original ? "iguales" : "DISTINTOS", uint32_t(original.r3),
                       uint32_t(nuevos.r3), uint32_t(original.r8), uint32_t(nuevos.r8), uint32_t(original.r11),
                       uint32_t(nuevos.r11));
        } else if (total == kComprobarPrimeras) {
          REXLOG_INFO("[jdlz] nativa: {} llamadas comprobadas contra la original, todas iguales (bytes y registros); "
                      "sigue comprobando 1 de cada {}",
                      total, kComprobarUnaDeCada);
        }
      }
    }
  }
  const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Reloj::now() - antes).count());
  Anotar(valida, nativa, comprobada, salida, entrada, ns);
}
