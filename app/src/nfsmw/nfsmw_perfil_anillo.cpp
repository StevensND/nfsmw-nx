/* The sampler of the ring's profile. See nfsmw_perfil_anillo.h. */

#include "nfsmw_perfil_anillo.h"

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>

#include <array>
#include <string>

#include <fmt/format.h>

#if REX_PLATFORM_SWITCH
#include <switch.h>
#endif

REXCVAR_DEFINE_BOOL(nfsmw_perfil_anillo, true, "NFSMW",
                    "Perfil del hilo del anillo por muestreo (un byte de etapa y un hilo en el cuarto nucleo cada "
                    "250 us; linea [perfil_anillo] cada 10 s). Solo mide. Sin el cuarto nucleo no se arranca")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);

namespace nfsmw::perfil_anillo {

std::atomic<uint8_t> g_etapa{kFuera};
std::atomic<uint64_t> g_fotogramas{0};

namespace {

constexpr const char* kNombres[kNumEtapas] = {
    "fuera",        "decodificar",  "registros", "marcador", "dibujo",         "emparejar",
    "montar",       "grabar:prep",  "texturas",  "estado",   "vertices",       "indices",
    "constantes y dibujo", "espera GPU", "copias", "presentar", "WAIT_REG_MEM", "esperar subidas",
    "otros PM4"};

#if REX_PLATFORM_SWITCH
Thread g_hilo{};
bool g_creado = false;
std::atomic<bool> g_parar{false};

void Bucle(void*) {
  std::array<uint64_t, kNumEtapas> ns{};
  uint64_t muestras = 0;
  uint64_t anterior = armGetSystemTick();
  uint64_t inicio_informe = anterior;
  uint64_t fotogramas_informe = g_fotogramas.load(std::memory_order_relaxed);
  while (!g_parar.load(std::memory_order_relaxed)) {
    svcSleepThread(250'000);
    const uint64_t ahora = armGetSystemTick();
    const uint8_t e = g_etapa.load(std::memory_order_relaxed);
    ns[e < kNumEtapas ? e : kFuera] += armTicksToNs(ahora - anterior);
    anterior = ahora;
    ++muestras;
    const uint64_t intervalo_ns = armTicksToNs(ahora - inicio_informe);
    if (intervalo_ns < 10'000'000'000ull) {
      continue;
    }
    const uint64_t fotogramas_ahora = g_fotogramas.load(std::memory_order_relaxed);
    const double fotogramas = double(fotogramas_ahora - fotogramas_informe);
    if (fotogramas > 0) {
      uint64_t ocupado = 0;
      for (uint32_t i = 1; i < kNumEtapas; ++i) {
        ocupado += ns[i];
      }
      std::string detalle;
      for (uint32_t i = 1; i < kNumEtapas; ++i) {
        if (ns[i]) {
          detalle += fmt::format(", {} {:.2f}", kNombres[i], double(ns[i]) / 1e6 / fotogramas);
        }
      }
      REXLOG_INFO("[perfil_anillo] ultimos {:.0f} s ({} muestras, {:.1f} fotogramas/s): anillo ocupado {:.2f} ms por "
                  "fotograma ({:.1f} %), en ms por fotograma{}",
                  double(intervalo_ns) / 1e9, muestras, fotogramas * 1e9 / double(intervalo_ns),
                  double(ocupado) / 1e6 / fotogramas, 100.0 * double(ocupado) / double(intervalo_ns), detalle);
    }
    ns.fill(0);
    muestras = 0;
    inicio_informe = ahora;
    fotogramas_informe = fotogramas_ahora;
  }
}
#endif

}  // namespace

void Arrancar() {
#if REX_PLATFORM_SWITCH
  static std::atomic<bool> una{false};
  if (una.exchange(true) || !REXCVAR_GET(nfsmw_perfil_anillo)) {
    return;
  }
  u64 mascara = 0;
  if (R_FAILED(svcGetInfo(&mascara, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) || (mascara & 0x8) == 0) {
    REXLOG_INFO("[perfil_anillo] sin el cuarto nucleo (mascara {:#x}): el muestreador no se arranca", mascara);
    return;
  }
  // 0x3B: never above the audio (0x2B) or the ring; on core 3 it shares its turn with the preparer.
  if (R_FAILED(threadCreate(&g_hilo, Bucle, nullptr, nullptr, 0x8000, 0x3B, 3)) || R_FAILED(threadStart(&g_hilo))) {
    REXLOG_WARN("[perfil_anillo] no se pudo crear el hilo muestreador");
    return;
  }
  g_creado = true;
  REXLOG_INFO("[perfil_anillo] muestreador en el nucleo 3 a 0x3B, cada 250 us");
#endif
}

void Parar() {
#if REX_PLATFORM_SWITCH
  if (!g_creado) {
    return;
  }
  g_parar.store(true, std::memory_order_relaxed);
  threadWaitForExit(&g_hilo);
  threadClose(&g_hilo);
  g_creado = false;
#endif
}

}  // namespace nfsmw::perfil_anillo
