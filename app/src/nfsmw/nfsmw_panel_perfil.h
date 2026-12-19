// nfsmw - the performance panels (L + R + Up), after the Profiler of LM-NX and banjo-nx: the corner readout, the
// "Profiler" window and the "Profiler (NFSMW)" window. They are drawn over the game without taking the controller
// away. Every figure is measured: what cannot be measured yet is not shown. With the panels closed they only cost one
// read.
#pragma once

namespace nfsmw::panel_perfil {

// Once, at the start: L + R + Up opens these panels (with nfsmw_menu_antiguo, the SDK's overlay).
void Registrar();

// Called by the renderer and its frame accounting (deko3d_nfsmw_compat.cpp), on their threads.
void AnotarFotogramaJuego();
void AnotarPresentacion();
void AnotarGpu(double ms);
void AnotarHiloDeRender(double ms);

}  // namespace nfsmw::panel_perfil
