// nfsmw - frame handoff between the game's two threads without a Sleep(0) loop.
//
// WHY (PC profile of a race)
//   With the D3D wait already sleeping (nfsmw_espera_anillo.cpp), the thread that prepares the frames
//   (XThread F800002C) is still at 101 %: 41 % in yields and 12 % in the game's Sleep (sub_8262F258).
//   The game splits each frame between two threads with a flag at 0x82A2CF40:
//     - That thread, in sub_824411B8, waits in sub_82441F18 for the flag to go back to 0 (the previous
//       frame has been executed) by calling Sleep(0) (sub_8262D988) in a loop. Then sub_82442058 sets it
//       to 1 and fills the command list 0x82909650 inside sub_82445660.
//     - The "Main XThread", in sub_82441CC8, waits with another Sleep(0) loop for the flag to be 1, runs
//       the commands (sub_823C83F8), sets it to 0 and immediately calls sub_8262DE18 (a game trace).
//   On the console both threads run at 44-83 % in a race.
//
// WHAT IT DOES
//   The Sleep(0) calls of those two loops (return addresses 0x82441FB4 and 0x82441D24) sleep until the
//   flag changes, or at most nfsmw_espera_fotograma_max_us, instead of yielding. The change is signaled by
//   the entry to sub_82445660 (right after setting it to 1) and by the call to sub_8262DE18 (right after
//   setting it to 0). The game's loop checks the flag again, so an extra notification changes nothing and
//   a lost one only costs the maximum time. The game's other Sleep calls are not touched.
//
// MEASURED ON THE CONSOLE (race, no overclock), AND WHAT IS NOT KNOWN
//   Per 10 s window: the preparer between 736 and 4888 waits (1.0 to 6.1 s asleep), the executor between
//   260 and 717 (0.1 to 1.1 s). In the worst window that is 434 waits/s for the preparer, 17.7 per frame,
//   and 21.7 ms of each frame with that thread asleep. That is not a problem by itself: the preparer
//   waits for the executor to finish the command list, and while it waits it has nothing to do.
//   What the earlier counters could not tell: the average per wait was 1.23 ms with the timeout at
//   1.00 ms. That fits both "almost all use up the timeout" (the notification does not work) and "the
//   ones in between use it up and the last one is woken by the notification" (the notification works),
//   because on Horizon, with 3 cores and the ring thread at 95 %, getting back on the CPU after the
//   timeout already costs those tenths. That is why the waits ended by a notification and the worst one
//   are counted separately. Mostly by notification means the timeout can go up to 4-8 ms, removing 15
//   wakeups per frame at no cost; almost none means the notification is broken and the handoff pays up to
//   1 ms of delay on every delivery.

#include "nfsmw_esperas_tiron.h"

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include "nfsmw_informe_diferido.h"  // deferred reports
#include <rex/thread.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <fmt/format.h>

#if REX_PLATFORM_SWITCH
// Only for RexSwitchSetCurrentThreadPriorityOk. switch.h is deliberately not included.
#include "../../../sdk/src/core/threading_switch.h"  // nfsmw-nx (2026-12-03, rebase): the base SDK's
#include "nfsmw_nucleo3.h"
#endif

/*
 * The two handoff threads, one step above the rest of the game.
 *
 * What the logs showed. This file's log reports the worst wait of each 10 s window, and with a
 * 1 ms timeout it comes out again and again between 7 and 17 ms (executor, worst 16.94; preparer, worst
 * 17.20). A wait with a 1 ms timeout can only last 17 ms if the thread, already awake, does not get a
 * core. And that is exactly what to expect: the game's threads all run at 0x3B, the only priority that
 * Horizon shares in 10 ms time slices, with the CPU at 280 % out of 300. The thread that sets the frame
 * pace (Main XThread, the executor) wakes up and sits in the queue behind another game thread until
 * that one's slice runs out. A 33 ms frame plus a lost slice is the jump to 50 ms that is seen as a
 * stutter.
 *
 * And it rules out the other explanation: the ring dropped from 80.8 to 75.7 % CPU and the FPS did not
 * move, while the Main XThread stayed at 77-80 % over several builds. The game thread is now the
 * limiting factor, not the ring.
 *
 * 0x3A (lower number = higher priority) preempts the other game threads on wakeup, and stays below
 * the ring (0x2D), the presenter (0x2C) and the audio (0x2B), which are not touched.
 *
 * The risk, and why it is acceptable: below 0x3B Horizon does not time-slice, so a thread at 0x3A
 * that never yields would starve the 0x3B threads on that core. These two yield: they block in the
 * handoff hundreds of times per second (this same log counts it), the executor in the D3D wait
 * (nfsmw_espera_anillo.cpp), and neither goes above 80 % of a core; and with mask 0x7 the others have
 * two more cores. If something still got stuck, 0 restores the previous behavior.
 *
 * It is applied on each thread's first wait, which is when we know which is which.
 */
REXCVAR_DEFINE_BOOL(nfsmw_ejecutor_sin_vueltas, true, "NFSMW",
                    "24/09 (build 169): el Main XThread espera las ordenes del preparador DURMIENDO en pausas cortas "
                    "en vez de dar vueltas sin parar en sub_82441CC8 (12,6 % de un nucleo en la 162). false = como "
                    "antes");
REXCVAR_DEFINE_INT32(nfsmw_ejecutor_pausa_us, 100, "NFSMW",
                     "Pausa del ejecutor mientras espera ordenes (us). Menos = responde antes y gasta mas CPU");
REXCVAR_DEFINE_INT32(nfsmw_ejecutor_espera_max_us, 2000, "NFSMW",
                     "Como mucho esto (us) por espera del ejecutor; luego el bucle del juego vuelve a mirar");

REXCVAR_DEFINE_INT32(nfsmw_relevo_prioridad, 0x3A, "NFSMW",
                     "Switch: prioridad de Horizon de los dos hilos del relevo de fotogramas (el que "
                     "prepara y el que ejecuta, Main XThread). 0 = no tocar (0x3B, como el resto del "
                     "juego). 0x3A = un escalon por encima de los demas hilos del juego, para que al "
                     "despertar no esperen un turno de 10 ms")
    .range(0, 0x3B)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(nfsmw_espera_fotograma_bloqueante, true, "NFSMW",
                    "Relevo de fotogramas entre los dos hilos del juego (bandera 0x82A2CF40): duermen hasta el "
                    "cambio en vez de llamar a Sleep(0) en bucle")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nfsmw_espera_fotograma_max_us, 1000, "NFSMW",
                     "Espera maxima por vuelta del relevo de fotogramas, en microsegundos")
    .range(100, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {

constexpr uint32_t kBandera = 0x82A2CF40;
constexpr uint32_t kRetornoPreparador = 0x82441FB4;  // Sleep(0) of sub_82441F18: waits for the flag to stop being 1
constexpr uint32_t kRetornoEjecutor = 0x82441D24;  // Sleep(0) of sub_82441CC8: waits for the flag to stop being 0

std::mutex g_mutex;
std::condition_variable g_cv;
std::atomic<uint32_t> g_cambios{0};
std::atomic<int> g_esperando{0};

std::atomic<uint64_t> g_esperas_preparador{0};
std::atomic<uint64_t> g_esperas_ejecutor{0};
std::atomic<uint64_t> g_ns_preparador{0};
std::atomic<uint64_t> g_ns_ejecutor{0};
// How many waits end because the notification arrives and how many use up the timeout, as in
// nfsmw_espera_anillo.cpp ("N terminadas por avance del anillo"). Without this, "the handoff wakes up
// immediately" cannot be told apart from "the notification never arrives and the whole timeout is always
// paid", and in a console measurement the average per wait (1.23 ms with a cap of 1.00) fit both. The
// answer tells whether nfsmw_espera_fotograma_max_us can be raised (fewer wakeups, same delay) or whether
// raising it would add up to that timeout of delay to each handoff.
std::atomic<uint64_t> g_avisos_preparador{0};
std::atomic<uint64_t> g_avisos_ejecutor{0};
std::atomic<uint64_t> g_ns_max_preparador{0};
std::atomic<uint64_t> g_ns_max_ejecutor{0};
std::atomic<int64_t> g_siguiente_informe_ms{0};
// The executor with no commands (see the sub_823C83F8 hook).
std::atomic<uint64_t> g_sin_ordenes_esperas{0};
std::atomic<uint64_t> g_sin_ordenes_pausas{0};
std::atomic<uint64_t> g_sin_ordenes_ns{0};
/*
 * WHERE THE WAITS WITHOUT COMMANDS FALL. In heavy places the main thread spends ~4.5 ms a frame catching up with the
 * preparer. To know which part of the fill makes it wait, those ns are split by the moment of the fill (ms since the
 * entry to sub_82445660) and by the part of the list already written (tenths of the commands the previous fill
 * wrote). It only counts.
 */
constexpr int kTramosMs = 9;  // <1, <2, <4, <8, <12, <16, <20, <25, resto
constexpr int64_t kTramoMsFin[kTramosMs - 1] = {1, 2, 4, 8, 12, 16, 20, 25};
std::atomic<int64_t> g_inicio_lista_ns{0};
std::atomic<uint32_t> g_ordenes_lista_anterior{0};
std::atomic<uint32_t> g_ordenes_al_entrar{0};
std::atomic<uint64_t> g_ns_ordenes{0};          // the executor inside the commands (the [ejecutor] line)
std::atomic<uint64_t> g_llenados_ejecutor{0};   // and the frames (fills) of that same window
std::atomic<uint64_t> g_ns_present{0};          // the Present's command (82463578), which waits for the refresh
constexpr uint32_t kLista = 0x82909650;
std::atomic<uint64_t> g_hueco_ms_ns[kTramosMs] = {};
std::atomic<uint64_t> g_hueco_decimo_ns[11] = {};  // tenths 0-9 and "more than the previous fill"
std::atomic<uint64_t> g_llenados{0};
std::atomic<uint64_t> g_llenado_ns{0};
std::atomic<uint64_t> g_llenado_ordenes{0};
/*
 * All those waits fall before the eighth command, in the first 8 ms. To see what causes it: when each of the fill's
 * first 24 commands comes out (ms since its start) and who queues it (lr), and how long the scenery culling of each
 * view takes (CullView, sub_824C33D0, inside DoCulling, sub_824C3468) with the draws it leaves. It only counts.
 */
constexpr int kOrdenesLinea = 24;
std::atomic<uint64_t> g_orden_ns[kOrdenesLinea] = {};
std::atomic<uint64_t> g_cull_ns[24] = {};
std::atomic<uint64_t> g_cull_dibujos[24] = {};
std::atomic<uint64_t> g_docull_ns{0};
std::atomic<uint64_t> g_docull_inicio_ns{0};  // since the start of the fill
std::atomic<uint64_t> g_orden_vistas[kOrdenesLinea] = {};  // in how many fills command n was seen to arrive

/*
 * Wakeup delay, measured rather than inferred from the "worst".
 *
 * It is the time from when the other thread notifies (or the timeout expires) until the sleeping one
 * really runs again. With spare CPU it is tenths of a millisecond; if the scheduler holds it back, it
 * is milliseconds. What counts are the ones above 3 ms: each one is a frame that can jump from the 33 ms
 * vblank to the 50 ms one. This is the measurement that says whether nfsmw_relevo_prioridad helps:
 * going from 0 to 0x3A must lower the number of "late" ones.
 */
std::atomic<int64_t> g_ultimo_aviso_ns{0};
std::atomic<uint64_t> g_despertar_ns{0};
std::atomic<uint64_t> g_despertar_n{0};
std::atomic<uint64_t> g_despertar_tardios{0};  // more than 3 ms
std::atomic<uint64_t> g_despertar_max_ns{0};
constexpr int64_t kDespertarTardioNs = 3000000;

int64_t AhoraNs() {
#if defined(__SWITCH__) && defined(__aarch64__)
  // The system counter (19.2 MHz) without a kernel call, as in nfsmw_d3d_registros_nativo.cpp.
  uint64_t ticks;
  asm volatile("mrs %0, cntpct_el0" : "=r"(ticks));
  return int64_t(ticks * 625 / 12);
#else
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
#endif
}

void AnotarDespertar(int64_t retraso_ns) {
  if (retraso_ns < 0) {
    retraso_ns = 0;
  }
  g_despertar_ns.fetch_add(uint64_t(retraso_ns), std::memory_order_relaxed);
  g_despertar_n.fetch_add(1, std::memory_order_relaxed);
  if (retraso_ns > kDespertarTardioNs) {
    g_despertar_tardios.fetch_add(1, std::memory_order_relaxed);
  }
  uint64_t previo = g_despertar_max_ns.load(std::memory_order_relaxed);
  while (uint64_t(retraso_ns) > previo &&
         !g_despertar_max_ns.compare_exchange_weak(previo, uint64_t(retraso_ns),
                                                   std::memory_order_relaxed)) {
  }
}

// Once per thread: raises its priority the first time it enters the handoff. The role is given by the
// return address, so there is no need to know in advance which thread is which.
void SubirPrioridadUnaVez(bool& hecho, const char* papel, const char* clave_nucleo3) {
  if (hecho) {
    return;
  }
  hecho = true;
#if REX_PLATFORM_SWITCH
  const int32_t prioridad = REXCVAR_GET(nfsmw_relevo_prioridad);
  if (prioridad >= 0x1C && prioridad <= 0x3B) {
    const bool ok = RexSwitchSetCurrentThreadPriorityOk(int(prioridad));
    REXLOG_INFO("[espera_fotograma] hilo {} del relevo a prioridad {:#x} ({})", papel,
                uint32_t(prioridad), ok ? "aceptada" : "RECHAZADA por el kernel");
  } else {
    REXLOG_INFO("[espera_fotograma] hilo {} del relevo: prioridad sin tocar (0x3B)", papel);
  }
  nfsmw::nucleo3::QuizaAlNucleo3(clave_nucleo3);  // only with a 4-core forwarder
#else
  (void)papel;
  (void)clave_nucleo3;
#endif
}

void Maximo(std::atomic<uint64_t>& destino, uint64_t valor) {
  uint64_t previo = destino.load(std::memory_order_relaxed);
  while (valor > previo && !destino.compare_exchange_weak(previo, valor, std::memory_order_relaxed)) {
  }
}

uint32_t Leer32(const uint8_t* base, uint32_t direccion) {  // address < 0xE0000000: no physical offset
  uint32_t v = 0;
  std::memcpy(&v, base + direccion, sizeof(v));
  return __builtin_bswap32(v);
}

// Whether someone is waiting is checked with the lock held (as in nfsmw_espera_anillo.cpp): without the
// lock, each side may not yet see what the other wrote and the notification is lost; here it would cost
// the maximum time, a stutter of up to 1 ms.
void Avisar() {
  g_ultimo_aviso_ns.store(AhoraNs(), std::memory_order_relaxed);
  g_cambios.fetch_add(1, std::memory_order_acq_rel);
  bool avisar;
  {
    std::lock_guard<std::mutex> cerrojo(g_mutex);
    avisar = g_esperando.load(std::memory_order_acquire) > 0;
  }
  if (avisar) {
    g_cv.notify_all();
  }
}

// Sleeps until the flag stops being 'valor', until a notification or at most the maximum time. Returns
// the nanoseconds slept; 'por_aviso' says whether it ended because the condition was met (notification
// or flag already changed) rather than by using up the timeout.
uint64_t Esperar(const uint8_t* base, uint32_t valor, bool& por_aviso) {
  por_aviso = true;
  const uint32_t visto = g_cambios.load(std::memory_order_acquire);
  if (Leer32(base, kBandera) != valor) {
    return 0;
  }
  const auto antes = std::chrono::steady_clock::now();
  const int64_t plazo_us = REXCVAR_GET(nfsmw_espera_fotograma_max_us);
  {
    std::unique_lock<std::mutex> cerrojo(g_mutex);
    g_esperando.fetch_add(1, std::memory_order_acq_rel);
    // wait_for with a predicate returns false only if the timeout expired with the predicate still unmet.
    por_aviso = g_cv.wait_for(cerrojo, std::chrono::microseconds(plazo_us),
                              [base, valor, visto] {
                                return g_cambios.load(std::memory_order_acquire) != visto ||
                                       Leer32(base, kBandera) != valor;
                              });
    g_esperando.fetch_sub(1, std::memory_order_acq_rel);
  }
  const auto despues = std::chrono::steady_clock::now();
  const uint64_t dormido =
      uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(despues - antes).count());
  // Wakeup delay: from the notification if there was one; if the timeout expired, how far past it.
  const int64_t ahora_ns = AhoraNs();
  if (por_aviso && g_cambios.load(std::memory_order_acquire) != visto) {
    AnotarDespertar(ahora_ns - g_ultimo_aviso_ns.load(std::memory_order_relaxed));
  } else if (!por_aviso) {
    AnotarDespertar(int64_t(dormido) - plazo_us * 1000);
  }
  return dormido;
}

void Informe() {
  using namespace std::chrono;
  const int64_t ahora = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
  int64_t siguiente = g_siguiente_informe_ms.load(std::memory_order_relaxed);
  if (ahora < siguiente) {
    return;
  }
  if (siguiente == 0) {
    g_siguiente_informe_ms.store(ahora + 10000, std::memory_order_relaxed);
    return;
  }
  if (!g_siguiente_informe_ms.compare_exchange_strong(siguiente, ahora + 10000)) {
    return;
  }
  const uint64_t esperas_p = g_esperas_preparador.exchange(0);
  const uint64_t esperas_e = g_esperas_ejecutor.exchange(0);
  NFSMW_INFORME_DIFERIDO("[espera_fotograma] ultimos 10 s: preparador {} esperas ({} por aviso, {:.1f} ms durmiendo, "
              "peor {:.2f} ms), ejecutor {} esperas ({} por aviso, {:.1f} ms durmiendo, peor {:.2f} ms); "
              "plazo {} us",
              esperas_p, g_avisos_preparador.exchange(0), double(g_ns_preparador.exchange(0)) / 1e6,
              double(g_ns_max_preparador.exchange(0)) / 1e6, esperas_e, g_avisos_ejecutor.exchange(0),
              double(g_ns_ejecutor.exchange(0)) / 1e6, double(g_ns_max_ejecutor.exchange(0)) / 1e6,
              REXCVAR_GET(nfsmw_espera_fotograma_max_us));
  // The executor sleeps while waiting for commands instead of spinning.
  {
    const uint64_t ns = g_ns_ordenes.exchange(0, std::memory_order_relaxed);
    const uint64_t present = g_ns_present.exchange(0, std::memory_order_relaxed);
    const uint64_t llenados = g_llenados_ejecutor.exchange(0, std::memory_order_relaxed);
    const double k = llenados ? 1.0 / 1e6 / double(llenados) : 0.0;
    NFSMW_INFORME_DIFERIDO("[ejecutor] ultimos 10 s: {:.2f} ms por fotograma ejecutando ordenes sin el Present ({:.2f} "
                           "con el; {} fotogramas)",
                           double(ns > present ? ns - present : 0) * k, double(ns) * k, llenados);
  }
  // The executor waits for commands asleep and not spinning.
  NFSMW_INFORME_DIFERIDO("[espera_fotograma] ejecutor sin ordenes: {} esperas, {} pausas de {} us, {:.1f} ms durmiendo "
              "(antes, dando vueltas)",
              g_sin_ordenes_esperas.exchange(0), g_sin_ordenes_pausas.exchange(0),
              REXCVAR_GET(nfsmw_ejecutor_pausa_us), double(g_sin_ordenes_ns.exchange(0)) / 1e6);
  // Where those waits fall (see g_hueco_*). All in ms per fill.
  {
    const uint64_t llenados = g_llenados.exchange(0);
    const double k = llenados ? 1.0 / 1e6 / double(llenados) : 0.0;
    double ms[kTramosMs], dec[11];
    for (int i = 0; i < kTramosMs; ++i) ms[i] = double(g_hueco_ms_ns[i].exchange(0)) * k;
    for (int i = 0; i < 11; ++i) dec[i] = double(g_hueco_decimo_ns[i].exchange(0)) * k;
    NFSMW_INFORME_DIFERIDO(
        "[espera_fotograma] huecos por llenado ({} llenados, {:.2f} ms y {:.0f} ordenes de media): por ms del llenado "
        "<1 {:.2f} <2 {:.2f} <4 {:.2f} <8 {:.2f} <12 {:.2f} <16 {:.2f} <20 {:.2f} <25 {:.2f} resto {:.2f}; por decimo "
        "de la lista {:.2f} {:.2f} {:.2f} {:.2f} {:.2f} {:.2f} {:.2f} {:.2f} {:.2f} {:.2f} mas {:.2f}",
        llenados, double(g_llenado_ns.exchange(0)) * k, llenados ? double(g_llenado_ordenes.exchange(0)) / llenados : 0.0,
        ms[0], ms[1], ms[2], ms[3], ms[4], ms[5], ms[6], ms[7], ms[8], dec[0], dec[1], dec[2], dec[3], dec[4], dec[5],
        dec[6], dec[7], dec[8], dec[9], dec[10]);
    // Second measurement: the first commands and the culling by view, in ms per fill.
    std::string ordenes;
    for (int i = 0; i < kOrdenesLinea; ++i) {
      const uint64_t vistas_i = g_orden_vistas[i].exchange(0);
      const uint64_t ns_i = g_orden_ns[i].exchange(0);
      if (vistas_i != 0) {
        ordenes += fmt::format(" {}@{:.2f}x{}", i, double(ns_i) / 1e6 / double(vistas_i), vistas_i);
      }
    }
    std::string vistas;
    for (int i = 0; i < 24; ++i) {
      const uint64_t ns = g_cull_ns[i].exchange(0);
      const uint64_t dib = g_cull_dibujos[i].exchange(0);
      if (ns != 0) {
        vistas += fmt::format(" v{}={:.2f}ms/{:.0f}", i, double(ns) * k, llenados ? double(dib) / llenados : 0.0);
      }
    }
    NFSMW_INFORME_DIFERIDO("[espera_fotograma] DoCulling {:.2f} ms empezando a {:.2f} ms del llenado; por vista:{}",
                           double(g_docull_ns.exchange(0)) * k, double(g_docull_inicio_ns.exchange(0)) * k, vistas);
    NFSMW_INFORME_DIFERIDO("[espera_fotograma] llegada de las ordenes vista desde la espera (n@ms de media x "
                           "llenados en que se vio):{}",
                           ordenes);
  }
  // What decides whether nfsmw_relevo_prioridad helps. See g_despertar_*.
  const uint64_t n = g_despertar_n.exchange(0);
  const uint64_t ns = g_despertar_ns.exchange(0);
  NFSMW_INFORME_DIFERIDO("[espera_fotograma] despertar: medio {:.3f} ms, peor {:.2f} ms, {} TARDIOS (mas de 3 ms) de {}; "
              "prioridad del relevo {:#x}",
              n ? double(ns) / 1e6 / double(n) : 0.0, double(g_despertar_max_ns.exchange(0)) / 1e6,
              g_despertar_tardios.exchange(0), n, uint32_t(REXCVAR_GET(nfsmw_relevo_prioridad)));
}

}  // namespace

// The game's Sleep(ms): li r4,0 and a jump to sub_8262F258. The two handoff loops only check the flag on
// return.
REX_EXTERN(__imp__sub_8262D988);
REX_HOOK_RAW(sub_8262D988) {
  static const bool activo = REXCVAR_GET(nfsmw_espera_fotograma_bloqueante);
  if (activo && ctx.r3.u32 == 0) {
    const uint32_t retorno = uint32_t(ctx.lr);
    if (retorno == kRetornoPreparador) {
      thread_local bool prioridad_puesta = false;
      SubirPrioridadUnaVez(prioridad_puesta, "preparador", "preparador");
      bool por_aviso = false;
      const uint64_t ns = Esperar(base, 1, por_aviso);
      g_esperas_preparador.fetch_add(1, std::memory_order_relaxed);
      g_ns_preparador.fetch_add(ns, std::memory_order_relaxed);
      if (por_aviso) {
        g_avisos_preparador.fetch_add(1, std::memory_order_relaxed);
      }
      Maximo(g_ns_max_preparador, ns);
      nfsmw::esperas::Sumar(nfsmw::esperas::kRelevoPreparador, ns);  // 24/09 (build 164)
      Informe();
      ctx.r3.u64 = 0;
      return;
    }
    if (retorno == kRetornoEjecutor) {
      thread_local bool prioridad_puesta = false;
      SubirPrioridadUnaVez(prioridad_puesta, "ejecutor (Main XThread)", "ejecutor");
      bool por_aviso = false;
      const uint64_t ns = Esperar(base, 0, por_aviso);
      g_esperas_ejecutor.fetch_add(1, std::memory_order_relaxed);
      g_ns_ejecutor.fetch_add(ns, std::memory_order_relaxed);
      if (por_aviso) {
        g_avisos_ejecutor.fetch_add(1, std::memory_order_relaxed);
      }
      Maximo(g_ns_max_ejecutor, ns);
      nfsmw::esperas::Sumar(nfsmw::esperas::kRelevoEjecutor, ns);  // 24/09 (build 164)
      ctx.r3.u64 = 0;
      return;
    }
  }
  __imp__sub_8262D988(ctx, base);
}

/*
 * During stutters the preparer slept almost half of the time in here (sub_826E8EE8 <- sub_8245DE88 <-
 * sub_82285F78 <- sub_823AFF80), in a loop of KeWaitForSingleObject and Sleep on an object with virtual
 * calls (states 1 and 7). Measurement only: how long it lasts, the object's vtable and the caller, for
 * the "[tiron]" line. It changes nothing of what it does.
 */
REX_EXTERN(__imp__sub_826E8EE8);
REX_HOOK_RAW(sub_826E8EE8) {
  const uint32_t objeto = ctx.r3.u32;
  const uint32_t llamante = uint32_t(ctx.lr);
  const auto antes = std::chrono::steady_clock::now();
  __imp__sub_826E8EE8(ctx, base);
  const uint64_t ns = uint64_t(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - antes).count());
  nfsmw::esperas::Sumar(nfsmw::esperas::kJuegoMedio, ns);
  if (objeto) {
    nfsmw::esperas::g_vtabla_medio.store(Leer32(base, objeto), std::memory_order_relaxed);
  }
  nfsmw::esperas::g_llamante_medio.store(llamante, std::memory_order_relaxed);
}

/*
 * The executor spun without sleeping while waiting for commands.
 *
 * Stack sampling in a race: the Main XThread spent 12.6 % of a core in the code of sub_82441CC8 itself (with LTO
 * it has sub_823C83F8 inlined). It is this loop (loc_82441D6C):
 *
 *     done = list[+12] == 0 || (list[+8] != 0 && list[+0] == list[+4]);
 *     while (!done) { sub_823C83F8(list, list[+0] - list[+4]); ...recompute done... }
 *
 * list = 0x82909650: +0 commands written by the preparer, +4 commands executed, +8 "the preparer has closed
 * the list", +12 list open. While the preparer is still writing (+8 == 0) and there are no new commands
 * (+0 == +4), sub_823C83F8 is called with 0 commands, returns at once, and is called again, without sleeping.
 * On the Xbox 360 that was a hardware thread; here it is one core out of 3, and the executor runs at 0x3A,
 * where Horizon does not time-slice: it does not give the core up to the game threads (0x3B) until it moves
 * elsewhere.
 *
 * Here, only in that call (return address 0x82441DC4) and only with 0 commands: it sleeps in short pauses
 * while the list is still open, not closed and without new commands, for at most
 * nfsmw_ejecutor_espera_max_us. Then the original is called as before (with 0 commands it does nothing), and
 * the game's loop checks the conditions again.
 */
constexpr uint32_t kRetornoOrdenes = 0x82441DC4;
REX_EXTERN(__imp__sub_823C83F8);

/*
 * (Diagnostics only, nfsmw_diag_ordenes) WHICH COMMANDS ARE IN THE TAIL OF EACH LIST.
 *
 * To know whether the preparer could start the next frame earlier (while the executor runs the list's tail:
 * post-processing, HUD, Present), it shows which commands come after the last 3D draw and how long they take. The
 * list (kLista) is a command buffer: +0 written, +4 run, +12 open, +20 end, +24 read; each command has its function
 * at +0 and its size at +4. sub_823C83F8 (list, n) runs up to n: here, one list every 10 s, the same loop (with its
 * 112-byte frame and the link at r1-112), timing each command. The "[ordenes]" line with
 * index:function@start_ms+length_us. Off it changes nothing.
 */
REXCVAR_DEFINE_BOOL(nfsmw_diag_ordenes, false, "NFSMW",
                    "16/12/2026, solo diagnostico: una lista de ordenes cada 10 s, con la funcion, el inicio y la "
                    "duracion de cada orden (linea [ordenes])")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {
struct OrdenDiag {
  uint32_t funcion;
  uint32_t inicio_us;
  uint32_t dur_us;
};
constexpr uint32_t kMaxOrdenesDiag = 256;
OrdenDiag g_od[kMaxOrdenesDiag];
uint32_t g_od_n = 0;
bool g_od_grabando = false;
int64_t g_od_t0 = 0, g_od_siguiente = 0, g_od_llenado = 0;

void EscribirOrdenes() {
  std::string s;
  for (uint32_t i = 0; i < g_od_n; ++i) {
    s += fmt::format(" {}:{:08X}@{:.2f}+{}", i, g_od[i].funcion, g_od[i].inicio_us / 1000.0, g_od[i].dur_us);
  }
  REXLOG_INFO("[ordenes] lista de {} ordenes (el llenado empezo {:.2f} ms antes de la primera):{}", g_od_n,
              g_od_llenado / 1e6, s);
}

// true if it ran the commands itself (the original is not needed).
bool DiagOrdenes(PPCContext& ctx, uint8_t* base) {
  const uint32_t lista = kLista;
  const int64_t ahora = AhoraNs();
  if (!g_od_grabando) {
    // It starts with a fill's first command (what was run == what there was when the preparer entered).
    if (ahora < g_od_siguiente || Leer32(base, lista + 4) != g_ordenes_al_entrar.load(std::memory_order_relaxed) ||
        Leer32(base, lista) == Leer32(base, lista + 4)) {
      return false;
    }
    g_od_grabando = true;
    g_od_n = 0;
    g_od_t0 = ahora;
    g_od_llenado = ahora - g_inicio_lista_ns.load(std::memory_order_relaxed);
  }
  uint32_t n = ctx.r4.u32;
  if (n == 0) {
    // Without commands to run: the normal path (the wait in short pauses below), looking first whether it has
    // finished.
    if (base[lista + 8] != 0 && Leer32(base, lista) == Leer32(base, lista + 4)) {
      g_od_grabando = false;
      g_od_siguiente = ahora + 10000000000LL;
      EscribirOrdenes();
    }
    return false;
  }
  const uint32_t r1 = ctx.r1.u32;
  if (Leer32(base, lista + 12) != 0 && n != 0) {
    ctx.r1.u64 = r1 - 112;
    const uint32_t enlace = __builtin_bswap32(r1);
    std::memcpy(base + (r1 - 112), &enlace, 4);
    while (n != 0) {
      const uint32_t orden = Leer32(base, lista + 24);
      --n;
      if (!(orden < Leer32(base, lista + 20))) break;
      if (Leer32(base, lista) == Leer32(base, lista + 4)) break;
      const uint32_t funcion = Leer32(base, orden);
      ctx.r4.u64 = funcion;
      ctx.r3.u64 = orden;
      ctx.lr = 0x823C8460;
      PPCFunc* f = rex::runtime::ResolveIndirectFunction(funcion);
      const int64_t t1 = AhoraNs();
      if (f) f(ctx, base);
      const int64_t t2 = AhoraNs();
      if (g_od_n < kMaxOrdenesDiag) {
        g_od[g_od_n++] = {funcion, uint32_t((t1 - g_od_t0) / 1000), uint32_t((t2 - t1) / 1000)};
      }
      const uint32_t siguiente = orden + Leer32(base, orden + 4);
      const uint32_t s_be = __builtin_bswap32(siguiente);
      std::memcpy(base + lista + 24, &s_be, 4);
      const uint32_t hechas = Leer32(base, lista + 4) + 1;
      const uint32_t h_be = __builtin_bswap32(hechas);
      std::memcpy(base + lista + 4, &h_be, 4);
      ctx.r11.u64 = siguiente;
      ctx.r3.u64 = hechas;
    }
    ctx.r1.u64 = r1;
  }
  // The list closed (+8) and all of it run: it is written.
  if (base[lista + 8] != 0 && Leer32(base, lista) == Leer32(base, lista + 4)) {
    g_od_grabando = false;
    g_od_siguiente = ahora + 10000000000LL;
    EscribirOrdenes();
  }
  return true;
}
}  // namespace

REX_HOOK_RAW(sub_823C83F8) {
  static const bool diag_ordenes = REXCVAR_GET(nfsmw_diag_ordenes);
  if (diag_ordenes && DiagOrdenes(ctx, base)) return;
  static const bool activo = REXCVAR_GET(nfsmw_ejecutor_sin_vueltas);
  if (activo && uint32_t(ctx.lr) == kRetornoOrdenes && ctx.r4.u32 == 0) {
    const uint32_t lista = ctx.r3.u32;
    const auto sin_ordenes = [base, lista] {
      return Leer32(base, lista + 12) != 0 && base[lista + 8] == 0 && Leer32(base, lista) == Leer32(base, lista + 4);
    };
    if (sin_ordenes()) {
      const int64_t antes_ns = AhoraNs();
      const uint32_t escritas = Leer32(base, lista);
      const auto antes = std::chrono::steady_clock::now();
      const auto pausa = std::chrono::microseconds(std::max(REXCVAR_GET(nfsmw_ejecutor_pausa_us), 10));
      const auto limite = antes + std::chrono::microseconds(std::max(REXCVAR_GET(nfsmw_ejecutor_espera_max_us), 50));
      uint64_t pausas = 0;
      do {
        rex::thread::Sleep(pausa);
        ++pausas;
      } while (sin_ordenes() && std::chrono::steady_clock::now() < limite);
      // If a new command arrived, when (the first one seen; with 100 us pauses).
      {
        const uint32_t ahora_escritas = Leer32(base, lista);
        const uint32_t n = ahora_escritas - g_ordenes_al_entrar.load(std::memory_order_relaxed);
        if (ahora_escritas != escritas && n < uint32_t(kOrdenesLinea)) {
          g_orden_ns[n].fetch_add(uint64_t(AhoraNs() - g_inicio_lista_ns.load(std::memory_order_relaxed)),
                                  std::memory_order_relaxed);
          g_orden_vistas[n].fetch_add(1, std::memory_order_relaxed);
        }
      }
      g_sin_ordenes_esperas.fetch_add(1, std::memory_order_relaxed);
      g_sin_ordenes_pausas.fetch_add(pausas, std::memory_order_relaxed);
      const uint64_t ns_sin_ordenes = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                   std::chrono::steady_clock::now() - antes)
                                                   .count());
      g_sin_ordenes_ns.fetch_add(ns_sin_ordenes, std::memory_order_relaxed);
      // Also in the stutter frame ("[tiron] juego" line, nfsmw_esperas_tiron.h).
      nfsmw::esperas::Sumar(nfsmw::esperas::kEjecutorSinOrdenes, ns_sin_ordenes);
      // The split by moment and by part of the list (see g_hueco_*).
      const int64_t desde_ms = (antes_ns - g_inicio_lista_ns.load(std::memory_order_relaxed)) / 1000000;
      int tramo = 0;
      while (tramo < kTramosMs - 1 && desde_ms >= kTramoMsFin[tramo]) ++tramo;
      g_hueco_ms_ns[tramo].fetch_add(ns_sin_ordenes, std::memory_order_relaxed);
      const uint32_t total = g_ordenes_lista_anterior.load(std::memory_order_relaxed);
      const uint32_t hechas = escritas - g_ordenes_al_entrar.load(std::memory_order_relaxed);
      const int decimo = total ? int(std::min<uint64_t>(10, uint64_t(hechas) * 10 / total)) : 10;
      g_hueco_decimo_ns[decimo].fetch_add(ns_sin_ordenes, std::memory_order_relaxed);
    }
  }
  if (ctx.r4.u32 != 0) {
    const int64_t t_ordenes = AhoraNs();
    __imp__sub_823C83F8(ctx, base);
    g_ns_ordenes.fetch_add(uint64_t(AhoraNs() - t_ordenes), std::memory_order_relaxed);
  } else {
    __imp__sub_823C83F8(ctx, base);
  }
}

// Right after the flag is set to 1 (sub_82442058).
// Also how long the preparer takes to fill the list (the whole call) and the time spent outside it between two
// fills (its simulation plus its handoff wait), for the "[tiron] juego" line. Once per frame.
REX_EXTERN(__imp__sub_82463578);
REX_HOOK_RAW(sub_82463578) {
  const int64_t t0 = AhoraNs();
  __imp__sub_82463578(ctx, base);
  g_ns_present.fetch_add(uint64_t(AhoraNs() - t0), std::memory_order_relaxed);
}

REX_EXTERN(__imp__sub_82445660);
REX_HOOK_RAW(sub_82445660) {
  Avisar();
  static int64_t fin_anterior_ns = 0;  // only called by the thread that prepares the frames
  const int64_t inicio_ns = AhoraNs();
  if (fin_anterior_ns != 0) {
    nfsmw::esperas::Sumar(nfsmw::esperas::kPreparadorFuera, uint64_t(inicio_ns - fin_anterior_ns));
  }
  // For the split of the main thread's gaps (g_hueco_*). The list may not start at 0: it counts from what was written
  // on entry.
  const uint32_t ordenes_al_entrar = Leer32(base, kLista);
  g_ordenes_al_entrar.store(ordenes_al_entrar, std::memory_order_relaxed);
  g_inicio_lista_ns.store(inicio_ns, std::memory_order_relaxed);
  __imp__sub_82445660(ctx, base);
  fin_anterior_ns = AhoraNs();
  nfsmw::esperas::Sumar(nfsmw::esperas::kPreparadorLista, uint64_t(fin_anterior_ns - inicio_ns));
  const uint32_t ordenes = Leer32(base, kLista) - ordenes_al_entrar;
  g_ordenes_lista_anterior.store(ordenes, std::memory_order_relaxed);
  g_llenados.fetch_add(1, std::memory_order_relaxed);
  g_llenados_ejecutor.fetch_add(1, std::memory_order_relaxed);
  g_llenado_ns.fetch_add(uint64_t(fin_anterior_ns - inicio_ns), std::memory_order_relaxed);
  g_llenado_ordenes.fetch_add(ordenes, std::memory_order_relaxed);
}

namespace nfsmw::relevo {
// Called by the hook of CullView and that of DoCulling (nfsmw_sombras_lod.cpp).
void AnotarCull(uint32_t vista, uint64_t ns, uint32_t dibujos) {
  const uint32_t id = (vista - 0x82A38070u) / 112u;
  if (vista >= 0x82A38070u && id < 24) {
    g_cull_ns[id].fetch_add(ns, std::memory_order_relaxed);
    g_cull_dibujos[id].fetch_add(dibujos, std::memory_order_relaxed);
  }
}
void AnotarDoCulling(int64_t inicio_ns, uint64_t ns) {
  g_docull_ns.fetch_add(ns, std::memory_order_relaxed);
  g_docull_inicio_ns.fetch_add(uint64_t(inicio_ns - g_inicio_lista_ns.load(std::memory_order_relaxed)),
                               std::memory_order_relaxed);
}
int64_t Ahora() { return AhoraNs(); }
}  // namespace nfsmw::relevo

// Right after it is set to 0 (sub_82441CC8); sub_82441F18 also calls it, and an extra notification does not matter.
REX_EXTERN(__imp__sub_8262DE18);
REX_HOOK_RAW(sub_8262DE18) {
  Avisar();
  __imp__sub_8262DE18(ctx, base);
}

/*
 * MEASURES ONLY, THE SYNCHRONISATION OF THE IMAGE CHANGE.
 *
 * SyncToPresentationInterval (sub_82598868) sets the flag and queues through the ring an interrupt whose callback is
 * THIS function; with r3 = interval << 16 | threshold it computes how many vblanks are left (D+15608 = last release
 * + interval - current vblanks) and, if none is, it releases at once only if the vertical position is past the
 * threshold; otherwise it arms 1. This notes which interval and threshold the game uses, how often it releases at
 * once or arms 1 or more, and how long it has been since the last vblank. One line every 10 s (deferred: this runs
 * on the ring's thread). It changes nothing.
 */
namespace nfsmw::flip {
std::atomic<int64_t> g_ultimo_vblank_us{0};  // set by BucleVblank (nfsmw_nativo_sistema.cpp) at each delivery
}  // namespace nfsmw::flip

namespace {
struct MedidaFlip {
  uint64_t llamadas = 0;
  uint64_t inmediatas = 0;       // the count is left at 0: the flag is released right there
  uint64_t una = 0;              // 1 vblank left
  uint64_t mas = 0;              // 2 or more (the interval is not over yet)
  uint64_t invalidas = 0;        // no valid device in r11
  uint64_t con_vblank = 0;       // samples with the time of the last vblank (those of the mean)
  uint64_t intervalos[4] = {};   // intervalo 1, 2, 3, otro
  uint32_t umbral_min = UINT32_MAX;
  uint32_t umbral_max = 0;
  double ms_desde_vblank = 0.0;  // suma
  double ms_desde_vblank_max = 0.0;
  std::chrono::steady_clock::time_point desde = std::chrono::steady_clock::now();
};
MedidaFlip g_medida_flip;  // only the thread that attends to the ring's interrupts
}  // namespace

REX_EXTERN(__imp__sub_82598798);
REX_HOOK_RAW(sub_82598798) {
  const uint32_t argumento = ctx.r3.u32;
  __imp__sub_82598798(ctx, base);
  const auto ahora = std::chrono::steady_clock::now();
  const int64_t ahora_us = std::chrono::duration_cast<std::chrono::microseconds>(ahora.time_since_epoch()).count();
  // The device is the one the original chose ([[0x82000B44]] or [[0x82000B48]] by the process type); on return it
  // leaves it in r11, which it does not touch after loading it.
  const uint32_t dispositivo = ctx.r11.u32;
  MedidaFlip& m = g_medida_flip;
  ++m.llamadas;
  if (dispositivo == 0 || dispositivo >= 0xE0000000u) {
    ++m.invalidas;  // it does not look like one of the game's pointers: not counted as a release
  } else if (const int32_t restantes = int32_t(Leer32(base, dispositivo + 15608)); restantes <= 0) {
    ++m.inmediatas;
  } else if (restantes == 1) {
    ++m.una;
  } else {
    ++m.mas;
  }
  const uint32_t intervalo = argumento >> 16;
  ++m.intervalos[intervalo >= 1 && intervalo <= 3 ? intervalo - 1 : 3];
  m.umbral_min = std::min(m.umbral_min, argumento & 0xFFFF);
  m.umbral_max = std::max(m.umbral_max, argumento & 0xFFFF);
  const int64_t vblank_us = nfsmw::flip::g_ultimo_vblank_us.load(std::memory_order_relaxed);
  if (vblank_us > 0 && ahora_us >= vblank_us) {
    const double ms = double(ahora_us - vblank_us) / 1000.0;
    m.ms_desde_vblank += ms;
    ++m.con_vblank;
    m.ms_desde_vblank_max = std::max(m.ms_desde_vblank_max, ms);
  }
  if (ahora - m.desde >= std::chrono::seconds(10)) {
    NFSMW_INFORME_DIFERIDO(
        "[flip] ultimos {:.1f} s (build 227, solo medida): {} sincronizaciones; liberadas al momento {}, cuenta de 1 "
        "{}, de 2 o mas {}, dispositivo no valido {}; intervalo 1/2/3/otro {}/{}/{}/{}; umbral {}-{}; desde el ultimo "
        "vblank {:.1f} ms de media (peor {:.1f}, {} muestras)",
        std::chrono::duration<double>(ahora - m.desde).count(), m.llamadas, m.inmediatas, m.una, m.mas, m.invalidas,
        m.intervalos[0], m.intervalos[1], m.intervalos[2], m.intervalos[3],
        m.umbral_min == UINT32_MAX ? 0u : m.umbral_min, m.umbral_max,
        m.con_vblank ? m.ms_desde_vblank / double(m.con_vblank) : 0.0, m.ms_desde_vblank_max, m.con_vblank);
    m = MedidaFlip{};
  }
}
