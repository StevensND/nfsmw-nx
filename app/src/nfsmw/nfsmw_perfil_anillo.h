#pragma once

/*
 * (From SwitchWaker.) PROFILE OF THE RING'S THREAD BY SAMPLING.
 *
 * The ring leaves in a byte which stage it is in (one write a scope, without reading the clock). A sampler thread,
 * on the fourth core at 0x3B, looks at that byte every ~250 us and adds the real time gone by to the stage it sees.
 * Every 10 s it writes a "[perfil_anillo]" line with each stage's ms a frame. Timing each scope with the clock would
 * cost far more; this has no bias and covers every draw.
 *
 * Measures only: it changes no data, neither the picture nor the audio. Without the fourth core it does not start
 * (it takes no CPU from cores 0-2).
 */

#include <atomic>
#include <cstdint>

namespace nfsmw::perfil_anillo {

enum Etapa : uint8_t {
  kFuera = 0,         // the ring sleeps waiting for data (or it is not the ring)
  kDecodificar,       // the packet loop, between packets
  kRegistros,         // packets of type 0 and 1
  kMarcador,          // FlushState's marker (ProcesarMarcador)
  kDibujo,            // DRAW_INDX: the packet's registers, counts and what has no stage of its own
  kEmparejar,         // EmparejarDibujo
  kMontar,            // DibujarNativo up to RenderDk
  kGrabarPreparar,    // RenderDk::Dibujar, stages 0-5 (those of ns_etapas_)
  kGrabarTexturas,
  kGrabarEstado,
  kGrabarVertices,
  kGrabarIndices,
  kGrabarDibujo,
  kEsperaGpu,         // a slot's fence (Nucleo::EmpezarTrabajo)
  kCopia,             // resolves and clears
  kPresentar,         // XE_SWAP
  kEsperaRegMem,      // WAIT_REG_MEM
  kEsperaSubidas,     // EsperarSubidas before the read pointer is returned
  kOtrosPm4,          // the other packets of type 3
  kNumEtapas
};

extern std::atomic<uint8_t> g_etapa;
extern std::atomic<uint64_t> g_fotogramas;  // Swaps the ring has seen (only the ring writes it)

inline void Poner(Etapa e) { g_etapa.store(e, std::memory_order_relaxed); }

// Sets a stage and puts the earlier one back on exit.
class Ambito {
 public:
  explicit Ambito(Etapa e) : antes_(g_etapa.load(std::memory_order_relaxed)) { Poner(e); }
  ~Ambito() { g_etapa.store(antes_, std::memory_order_relaxed); }
  Ambito(const Ambito&) = delete;
  Ambito& operator=(const Ambito&) = delete;

 private:
  uint8_t antes_;
};

inline void ContarFotograma() {
  g_fotogramas.store(g_fotogramas.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

// From the ring's thread when it starts (it starts the sampler if due) and when the system closes.
void Arrancar();
void Parar();

}  // namespace nfsmw::perfil_anillo
