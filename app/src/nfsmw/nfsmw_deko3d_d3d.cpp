/*
 * THE INTEGRATION OF THE DEKO3D RENDERER AT DIRECT3D LEVEL.
 *
 * The renderer is the engine of renut_nx_ultimate_base over plume (deko3d on the Switch, Vulkan on the PC for
 * development) with a minimal D3D layer for the game's 2005 XDK. It is chosen with nfsmw_renderizador = "deko3d_d3d"
 * and only exists with the CMake option NFSMW_DEKO3D_D3D. What is here:
 *   - the choice (Activo), for the engine too (deko3d_nfsmw::Activo);
 *   - the engine's start and stop from the app (nfsmw_app.h);
 *   - the hooks of the addresses this port did not hook: Destroy, the submission to the ring, the fence increment,
 *     the counter of deferred blocks, InsertCallback and BeginIndexedVertices. With another renderer they call the
 *     original. The engine's other addresses are handed over by the port's hook that was already there
 *     (NFSMW_DEKO3D_D3D_CEDER).
 * After adding or removing hooks here, run tools/llamadas_directas.py (the translated code calls functions without a
 * hook directly).
 */
#include "nfsmw_deko3d_d3d.h"

#include <functional>
#include <memory>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/immediate_drawer.h>
#include <rex/ui/windowed_app_context.h>

#include "nfsmw_deko3d_d3d_app.h"

REXCVAR_DECLARE(std::string, nfsmw_renderizador);

#if NFSMW_DEKO3D_D3D

#include "gpu/overlay/app_integration.h"  // de Deko3D-NFSMW/src (gpu_nfsmw.cmake)

namespace renut::gpu {
void PedirSalida1080p(bool quiero);  // gpu/render/surfaces.h
void FijarConsultaSalida(void (*consulta)());  // gpu/render/surfaces.h
}

namespace nfsmw::deko3d_d3d {

bool Activo() {
  static const bool activo = REXCVAR_GET(nfsmw_renderizador) == "deko3d_d3d";
  return activo;
}

std::unique_ptr<rex::ui::ImmediateDrawer> CrearDrawer() {
  return renut::gpu::CreateOverlayDrawer();
}

bool Arrancar(rex::ui::WindowedAppContext& app_context, std::function<rex::ui::ImGuiDrawer*()> imgui_drawer) {
  REXLOG_INFO("[deko3d_d3d] Arrancando el renderizador a nivel de Direct3D (Deko3D-NFSMW)");
  return renut::gpu::StartRenderer(app_context, std::move(imgui_drawer));
}

void Redimensionar() {
  renut::gpu::OnWindowResized();
}

void PedirSalida1080p(bool quiero) {
  renut::gpu::PedirSalida1080p(quiero);
}

void FijarConsultaSalida(void (*consulta)()) {
  renut::gpu::FijarConsultaSalida(consulta);
}

void Parar() {
  renut::gpu::ShutdownRenderer();
}

}  // namespace nfsmw::deko3d_d3d

// The engine asks for itself by its own name.
namespace deko3d_nfsmw {
bool Activo() {
  return nfsmw::deko3d_d3d::Activo();
}
}  // namespace deko3d_nfsmw

// Written one by one (no macro): tools/llamadas_directas.py recognises REX_HOOK_RAW(sub_X) and gives the translated
// code's direct calls back to the hook.
REX_EXTERN(__imp__sub_82594C70);
REX_HOOK_RAW(sub_82594C70) {  // D3DResource_Destroy
  NFSMW_DEKO3D_D3D_CEDER(82594C70)
  __imp__sub_82594C70(ctx, base);
}
REX_EXTERN(__imp__sub_82596C18);
REX_HOOK_RAW(sub_82596C18) {  // submission to the primary ring (INDIRECT_BUFFER + CP_RB_WPTR)
  NFSMW_DEKO3D_D3D_CEDER(82596C18)
  __imp__sub_82596C18(ctx, base);
}
REX_EXTERN(__imp__sub_82596F90);
REX_HOOK_RAW(sub_82596F90) {  // fence increment
  NFSMW_DEKO3D_D3D_CEDER(82596F90)
  __imp__sub_82596F90(ctx, base);
}
REX_EXTERN(__imp__sub_825AAC08);
REX_HOOK_RAW(sub_825AAC08) {  // deferred blocks of EndTiling / EndZPass (dev+10492)
  NFSMW_DEKO3D_D3D_CEDER(825AAC08)
  __imp__sub_825AAC08(ctx, base);
}
REX_EXTERN(__imp__sub_82597D48);
REX_HOOK_RAW(sub_82597D48) {  // InsertCallback
  NFSMW_DEKO3D_D3D_CEDER(82597D48)
  __imp__sub_82597D48(ctx, base);
}
REX_EXTERN(__imp__sub_82593600);
REX_HOOK_RAW(sub_82593600) {  // BeginIndexedVertices
  NFSMW_DEKO3D_D3D_CEDER(82593600)
  __imp__sub_82593600(ctx, base);
}
REX_EXTERN(__imp__sub_825999D8);
REX_HOOK_RAW(sub_825999D8) {  // BeginZPass
  NFSMW_DEKO3D_D3D_CEDER(825999D8)
  __imp__sub_825999D8(ctx, base);
}
REX_EXTERN(__imp__sub_82599A88);
REX_HOOK_RAW(sub_82599A88) {  // EndZPass
  NFSMW_DEKO3D_D3D_CEDER(82599A88)
  __imp__sub_82599A88(ctx, base);
}
REX_EXTERN(__imp__sub_8258F670);
REX_HOOK_RAW(sub_8258F670) {  // Release of the query: with deko3d_d3d no pending result is written to it any more
  NFSMW_DEKO3D_D3D_CEDER(8258F670)
  __imp__sub_8258F670(ctx, base);
}
REX_EXTERN(__imp__sub_8258EA28);
REX_HOOK_RAW(sub_8258EA28) {  // packets of the occlusion query (Issue BEGIN/END): the sun's flare
  NFSMW_DEKO3D_D3D_CEDER(8258EA28)
  __imp__sub_8258EA28(ctx, base);
}

#else

namespace nfsmw::deko3d_d3d {
std::unique_ptr<rex::ui::ImmediateDrawer> CrearDrawer() {
  return nullptr;
}
bool Arrancar(rex::ui::WindowedAppContext&, std::function<rex::ui::ImGuiDrawer*()>) {
  return false;
}
void Redimensionar() {}
void Parar() {}
void PedirSalida1080p(bool) {}
void FijarConsultaSalida(void (*)()) {}
}  // namespace nfsmw::deko3d_d3d

#endif
