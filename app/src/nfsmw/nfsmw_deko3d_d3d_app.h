#pragma once

// What the app (nfsmw_app.h) calls of the deko3d renderer at Direct3D level (nfsmw_deko3d_d3d.cpp). Without the CMake
// option NFSMW_DEKO3D_D3D they do nothing and Activo() is false.

#include <functional>
#include <memory>

#include "nfsmw_deko3d_d3d.h"

namespace rex::ui {
class ImGuiDrawer;
class ImmediateDrawer;
class WindowedAppContext;
}  // namespace rex::ui

namespace nfsmw::deko3d_d3d {

// The drawer of the SDK's menus (the SDK asks for it in its "the app presents" mode).
std::unique_ptr<rex::ui::ImmediateDrawer> CrearDrawer();
// With the window made and before the game starts: the host's device and the menus.
bool Arrancar(rex::ui::WindowedAppContext& app_context, std::function<rex::ui::ImGuiDrawer*()> imgui_drawer);
void Redimensionar();
void Parar();
// Real 1920x1080 (the scene at 1.5x) or 1280x720.
void PedirSalida1080p(bool quiero);
// Called at each Swap, from the render thread and with its lock held: nothing that waits.
void FijarConsultaSalida(void (*consulta)());

}  // namespace nfsmw::deko3d_d3d
