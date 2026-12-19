// nfsmw - native renderer: what the graphics system gives each backend per draw, and the statistics and reports they
// share. Without a graphics API: the Vulkan backend (nfsmw_nativo_dibujos.h, nfsmw_nativo_destinos.cpp) and the
// deko3d one (nfsmw_dk_destinos.cpp) use it.

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace nfsmw::nativo {

struct EntradaShader;

// Categories of the GPU time (ContextoDestinos::MarcarGpu and report C2).
inline constexpr uint32_t kGpuOtros = 0;
inline constexpr uint32_t kGpuSombras = 1;   // depth-ONLY targets of 1600 or more
inline constexpr uint32_t kGpuEscena = 2;    // 1280
inline constexpr uint32_t kGpuReflejo = 3;   // 640
inline constexpr uint32_t kGpu320 = 4;       // 320: cube faces and blur
inline constexpr uint32_t kGpuMenores = 5;   // below 320
inline constexpr uint32_t kGpuCopias = 6;    // copies to a resolved texture
inline constexpr uint32_t kGpuBorrados = 7;  // colour and depth clears
// 1280 targets without depth: full-screen post-processing and HUD (the "scene" is left for those with depth, the
// geometry).
inline constexpr uint32_t kGpuEscenaSinProfundidad = 8;
// Not a kind of pass but the GPU's gap between the end of a work and the start of the next.
inline constexpr uint32_t kGpuHuecoEntreTrabajos = 9;
inline constexpr uint32_t kGpuCategorias = 10;
// Buckets of the histogram of intervals between Swaps. The top ones used to be all together in ">=50 ms", which hid
// the difference between a slow frame and a hitch.
inline constexpr uint32_t kCubetasSwap = 11;

// Stages of report C6. The last four split the pass change, the most expensive stage on the console and the one that
// varies most.
inline constexpr uint32_t kEtapasDibujo = 12;

struct PeticionDibujo {
  const uint32_t* registros = nullptr;       // the sink's register mirror
  const EntradaShader* vs = nullptr;
  const EntradaShader* ps = nullptr;
  std::span<const uint32_t> vs_microcodigo;  // patched by the D3D (last IM_LOAD)
  uint64_t generacion_vs = 0;                // changes with each VS IM_LOAD
  uint64_t generacion_constantes_vs = 0;     // changes on a write to 0x4000-0x43FF
  uint64_t generacion_constantes_ps = 0;     // changes on a write to 0x4400-0x47FF
  /*
   * The two most expensive stages of recording a draw are "textures" and the viewport/scissor. Both depend only on
   * registers that almost never change between consecutive draws, so the ring's sink keeps count of when they REALLY
   * change (it compares the value before it writes it, as with the constants) and the number arrives here.
   *
   * Use: keep the last value seen beside the result (the 48+16 texture slots and the 32 words of 1/size of the
   * shared block; the VkViewport, the VkRect2D and the ndc[4]) and skip the whole computation while it does not
   * change. A generation that goes up too often only makes more work, it never draws wrong.
   */
  uint64_t generacion_fetch = 0;             // cambia al escribir 0x4800-0x48BF (fetch constants)
  uint64_t generacion_encuadre = 0;          // viewport, scissor, clipping, rasterisation mode
  // kVeg* flags (nfsmw_nativo_ganchos.h) of the record it is drawn with; 0 = no verdict from the game
  // (nfsmw_d3d_vegetacion_juego).
  uint16_t vegetacion_juego = 0;
};

struct EstadisticasDibujos {
  uint64_t dibujados = 0;
  uint64_t rechazados = 0;
  uint64_t pipelines = 0;
  uint64_t texturas = 0;
  uint64_t subidas_textura = 0;
  uint64_t megas_subidos = 0;  // vertices, indices, constants and textures
  uint64_t megas_texturas = 0;  // texture images made (base level, without eviction)
  uint64_t ms_pipelines = 0;  // creando pipelines, acumulado
  // Totals for "C6 contadores" (the system prints the differences a report).
  uint64_t pases = 0;             // render passes empezados
  uint64_t envios_llenos = 0;     // submissions because the upload buffer was full
  uint64_t ns_envios_llenos = 0;  // inside those submissions, with the wait for the GPU
  uint64_t bytes_vertices = 0;
  // Deduplication of vertex uploads within the frame.
  uint64_t dedupe_aciertos = 0;
  uint64_t dedupe_bytes = 0;
  uint64_t dedupe_colisiones = 0;
  uint64_t bytes_indices = 0;
  uint64_t samplers = 0;          // samplers preparados
  uint64_t samplers_cache = 0;    // of them, resolved with the record's cache
  uint64_t ns_pases = 0;          // inside TerminarPase + EmpezarPase when the pass changes
  uint64_t ns_vertices = 0;       // copying vertices with a byte swap
  uint64_t entradas_calculadas = 0;   // CalcularEntrada because of another VS generation
  uint64_t ns_entradas = 0;           // inside CalcularEntrada
  uint64_t entradas_reutilizadas = 0; // EntradaDe with the same generation and VS
  uint64_t pases_por_generacion = 0;  // pass change because of a new command buffer
  uint64_t pases_por_destino = 0;     // pass change because of other targets
  uint64_t pases_reanudados = 0;      // the same pass, closed earlier by a copy or a clear
  uint64_t ns_render_pass = 0;        // in vkCmdBeginRenderPass + vkCmdEndRenderPass
  uint64_t texels_pases = 0;          // area opened, adding each pass opening
  // The same area, split by kind of target (indices kGpuSombras..kGpuMenores).
  std::array<uint64_t, kGpuCategorias> texels_por_categoria{};
  // Pass openings by kind of target, to know each one's mean area.
  std::array<uint64_t, kGpuCategorias> pases_por_categoria{};
  // Draws and triangles by kind of target. With each one's GPU time (report C2) it tells whether an expensive pass is
  // so because of geometry or of pixels.
  std::array<uint64_t, kGpuCategorias> dibujos_por_categoria{};
  // Draws without any colour to write, by whether their pixel shader is needed.
  uint64_t dibujos_ps_inutil = 0;
  uint64_t dibujos_ps_necesario = 0;
  // Draws of the shadow map by their constant c1 (g_bShadowMapAlphaEnabled).
  uint64_t sombras_alfa_activa = 0;
  uint64_t sombras_alfa_apagada = 0;
  std::array<uint64_t, kGpuCategorias> triangulos_por_categoria{};
  // Submissions (changes of upload slot) with the constants by UBO and in total, to separate the modes of
  // nfsmw_nativo_constantes_ubo_alternar_s in the report.
  uint64_t envios_ubo = 0;
  uint64_t envios = 0;
  // How many draws really change the 488 bytes of shared constants.
  uint64_t compartidas_miradas = 0;
  uint64_t compartidas_cambiadas = 0;
  uint64_t bytes_repetidos_fotograma = 0;  // nfsmw_nativo_diag_vertices_repetidos
  uint64_t bytes_iguales_anterior = 0;
  uint64_t ns_hash_vertices = 0;
  // Rejections by cause (Rechazar in the .cpp), from most to least.
  std::vector<std::pair<uint32_t, uint64_t>> causas;
  // Nanoseconds by stage of the draws that get recorded: state, indices, textures, pass, uploads, pipeline and
  // recording.
  std::array<uint64_t, kEtapasDibujo> etapas_ns{};
  // Scene draws that allow or prevent the early depth discard.
  uint64_t escena_con_descarte = 0;
  uint64_t escena_sin_descarte = 0;
  // Draws recorded with a stopwatch (1 of every 8): the divisor of etapas_ns and ns_vertices.
  uint64_t dibujados_cronometrados = 0;
  // Shadow map vegetation dropped on entry, before paying for indices, textures, upload and pass.
  uint64_t vegetacion_pronto = 0;
};

/*
 * Goes up each time the ring's thread attends to a wait of the GUEST for the GPU (WAIT_REG_MEM). It is the only
 * moment when the game may legally rewrite a range of vertices it has already referenced in this frame, so it is
 * where the upload deduplication has to forget what it noted. See nfsmw_nativo_vertices_dedupe.h.
 */
extern std::atomic<uint32_t> g_sincronizaciones_anillo;

/*
 * THE RING THREAD'S REPORTS ARE WRITTEN BY ANOTHER THREAD (nfsmw_nativo_informes_diferidos).
 *
 * The ring's periodic dump took some 30 ms, and not because of the formatting: the log is synchronous and every few
 * lines the SD card's FILE is flushed to the card, which caused hitches. The line is formatted on the calling thread
 * (it reads the ring's state, coherent only on its thread) and queued; the "NFSMW informes" thread (priority 0x3B)
 * writes it. The queue never blocks whoever queues: if it fills up, the line is lost and counted. Defined in
 * nfsmw_nativo_sistema.cpp.
 */
void InformeDiferido(std::string linea);

// As REXLOG_INFO, but the reports' thread writes to the SD card (InformeDiferido).
#define NFSMW_INFORME_ANILLO(...) ::nfsmw::nativo::InformeDiferido(fmt::format(__VA_ARGS__))

}  // namespace nfsmw::nativo
