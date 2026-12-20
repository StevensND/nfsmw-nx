/*
 * THE SWITCH'S FOURTH CORE.
 *
 * Origin: https://github.com/PalindromicBreadLoaf/ARMSX2-NX/issues/12. A normal homebrew only has cores 0-2 (mask
 * 0x7). Launched with a 4-core forwarder (Sphaira makes one) in application mode, the process gets 0xF and can use
 * core 3 too. The system already spends ~1/3 of that core, so about two thirds are left.
 *
 * What was learnt there and is kept here:
 * - Only ONE heavy thread goes to core 3, with mask 0x8. Letting all of them use it gave timing crashes in another
 *   port. The rest stay on 0-2: the SDK's wrapper of svcSetThreadCoreMask (threading_switch.cpp) guarantees it,
 *   because libnx gives each pthread the process's WHOLE mask.
 * - One more core does not split a thread's work: what can be expected is less competition on 0-2 and more regular
 *   frame times, not necessarily more FPS.
 *
 * Never the audio: XMA and the output stay where they are. With mask 0x7 (normal hbloader) it does nothing.
 */

#include "nfsmw_nucleo3.h"

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

#if REX_PLATFORM_SWITCH
#include "../../../sdk/src/core/threading_switch.h"  // nfsmw-nx (2026-12-03, rebase): the base SDK's
#include <switch.h>
#endif

REXCVAR_DEFINE_STRING(nfsmw_nucleo3_hilo, "grabador", "NFSMW",
                      "Switch con forwarder de 4 nucleos (Sphaira, modo aplicacion): que hilo pasa al cuarto nucleo. "
                      "ninguno, grabador, copias, preparador, ejecutor o anillo. Solo uno; los demas siguen en los "
                      "nucleos 0-2. Sin forwarder de 4 nucleos no hace nada.")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_INT32(nfsmw_nucleo3_mascara, 0xF, "NFSMW",
                     "Switch: máscara de núcleos del hilo que pasa al cuarto núcleo (nfsmw_nucleo3_hilo), siempre con el "
                     "núcleo 3 preferido. 8 = solo el núcleo 3 (como antes); 15 = cualquiera, para que el sistema lo "
                     "mueva a un núcleo libre cuando el 3 está ocupado")
    .range(8, 15)
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_INT32(nfsmw_nucleo3_preferido, 3, "NFSMW",
                     "Switch: núcleo preferido del hilo de nfsmw_nucleo3_hilo cuando su máscara es de varios núcleos "
                     "(nfsmw_nucleo3_mascara). En el 3 lo interrumpen el command stage de Renut y el sistema")
    .range(0, 3)
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_INT32(nfsmw_ejecutor_mascara, 7, "NFSMW",
                     "Switch con forwarder de 4 núcleos: máscara de núcleos del hilo principal (el ejecutor del relevo de "
                     "fotogramas), sin núcleo preferido. 7 = los núcleos 0-2 (como siempre); 15 = también el 3")
    .range(1, 15)
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);

#if REX_PLATFORM_SWITCH
extern "C" Result __real_svcSetThreadCoreMask(Handle handle, s32 preferred_core, u32 affinity_mask);
#endif

namespace nfsmw::nucleo3 {

#if REX_PLATFORM_SWITCH
// The thread that stayed on core 3, for Status Monitor's gaps (sdk/src/ui/switch_perf.cpp, OverlayMain).
std::atomic<uint32_t> g_hilo_nucleo3{0};
#endif

bool QuizaAlNucleo3(const char* papel) {
#if REX_PLATFORM_SWITCH
  static std::atomic<bool> primera{true};
  const uint64_t proceso = RexSwitchProcessCoreMask();
  // Read ONCE (static initialisation, safe among threads): a change needs a restart. Reading it in each thread copied
  // the std::string while the menu could be changing it, and a live change did not undo the thread already placed on
  // core 3.
  static const std::string elegido = [] {
    std::string valor = REXCVAR_GET(nfsmw_nucleo3_hilo);
#if NFSMW_DEKO3D
    // The recorder and the copy thread belong to the Vulkan renderer and do not exist in the deko3d build; with them
    // the fourth core stayed empty. The next one takes it: the relay's preparer (47-54 % of a core; on core 3 about
    // two thirds are left).
    if (valor == "grabador" || valor == "copias") {
      valor = "preparador";
    }
#endif
    return valor;
  }();
  if (primera.exchange(false)) {
    REXLOG_INFO("[cpu3] proceso: mascara {:#x} ({}); elegido «{}»; mascaras recortadas hasta ahora {}", proceso,
                (proceso & 0x8) ? "CON nucleo 3" : "sin nucleo 3: todo como siempre", elegido,
                RexSwitchCoreMasksTrimmed());
  }
  // The main thread (the relay's executor) with another mask, without a preferred core, so it can use core 3 when
  // cores 0-2 are taken by threads of higher priority (the render thread at 0x2C on core 1, the game's thread at
  // 0x2D). 7 = as always.
  if (std::strcmp(papel, "ejecutor") == 0 && (proceso & 0x8)) {
    static const uint32_t m_ejecutor = uint32_t(REXCVAR_GET(nfsmw_ejecutor_mascara));
    if (m_ejecutor != 0x7 && (m_ejecutor & ~proceso) == 0) {
      const Result rc_e = __real_svcSetThreadCoreMask(CUR_THREAD_HANDLE, -1, m_ejecutor);
      REXLOG_INFO("[cpu3] ejecutor: mascara {:#x}, rc={:#x}", m_ejecutor, uint32_t(rc_e));
    }
  }
  if (elegido != papel || (proceso & 0x8) == 0) {
    return false;
  }
  // One only: if two threads had the role (they should not), the second stays where it is.
  static std::atomic<bool> puesto{false};
  if (puesto.exchange(true)) {
    REXLOG_WARN("[cpu3] {}: otro hilo con el mismo papel; se queda en los nucleos 0-2", papel);
    return false;
  }
  int32_t pref_antes = -1, pref_despues = -1;
  uint64_t masc_antes = 0, masc_despues = 0;
  const int nucleo_antes = RexSwitchCurrentCore();
  const uint32_t rc = RexSwitchPinCurrentThreadToCore3(&pref_antes, &masc_antes, &pref_despues, &masc_despues);
  const bool ok = rc == 0 && masc_despues == 0x8;
  if (ok) g_hilo_nucleo3.store(threadGetCurHandle(), std::memory_order_release);
  // Core 3 was almost never free (the system, the music, the command stage) and the preparer, ready to work, waited
  // for its turn: the main thread spent 16-22 % of the slow windows without commands. With the mask of the four cores
  // it still prefers core 3, but the system can take it to a free one of 0-2. The real call: the SDK's wrapper
  // removes core 3 from any mask of more than one core.
  static const uint32_t mascara = uint32_t(REXCVAR_GET(nfsmw_nucleo3_mascara));
  static const int32_t preferido = REXCVAR_GET(nfsmw_nucleo3_preferido);
  if (ok && mascara != 0x8 && (mascara & 0x8) && (mascara & ~proceso) == 0 && (mascara & (1u << preferido))) {
    const Result rc2 = __real_svcSetThreadCoreMask(CUR_THREAD_HANDLE, preferido, mascara);
    REXLOG_INFO("[cpu3] {}: mascara {:#x} con el nucleo {} preferido, rc={:#x}", papel, mascara, preferido,
                uint32_t(rc2));
  }
  REXLOG_INFO("[cpu3] {}: antes preferido {} mascara {:#x} en el nucleo {}; SetThreadCoreMask(3, 0x8) rc={:#x}; "
              "despues preferido {} mascara {:#x}, corre en el {} -> {}",
              papel, pref_antes, masc_antes, nucleo_antes, rc, pref_despues, masc_despues, RexSwitchCurrentCore(),
              ok ? "EN EL NUCLEO 3" : "NO aplicado");
  return ok;
#else
  (void)papel;
  return false;
#endif
}

}  // namespace nfsmw::nucleo3

#if REX_PLATFORM_SWITCH
// The SDK pauses it a few ms now and then so Status Monitor's thread (priority 0x3F, core 3 only) can run: otherwise
// the overlay showed old data.
extern "C" uint32_t RexSwitchCore3HeavyThread(void) {
  return nfsmw::nucleo3::g_hilo_nucleo3.load(std::memory_order_acquire);
}
// Switch Frame Tap: the SDK tells when the heavy thread leaves core 3 to the capture tool, and when it comes back.
extern "C" void RexSwitchStreamChanged(bool left, bool attached) {
  if (left) {
    REXLOG_INFO("[cpu3] {}: el hilo pesado pasa a los nucleos 0-2",
                attached ? "hay un programa enganchado al juego (Switch Frame Tap)" : "switch_stream_free_core3 = 2");
  } else {
    REXLOG_INFO("[cpu3] el programa enganchado se ha soltado: el hilo pesado vuelve al nucleo 3");
  }
}
#endif
