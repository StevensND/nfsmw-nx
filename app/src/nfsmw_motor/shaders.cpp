//The game's shaders and vertex declarations.
//
// In this game shaders and declarations are objects of the game: CreateVertexShader (8259C038), CreatePixelShader
// (8259BC90) and CreateVertexDeclaration (8259C470) of the 2005 XDK make them and still run as they are (the game's
// shader load, 825A3AF0, reads their microcode; the device's mirror keeps their addresses at dev+20456, dev+12944 and
// dev+11408). Here they are given their host side, by the object's address:
//   - shaders: the cache's key is the XXH3 of the container the creation receives (virtualSize + physicalSize contiguous
//     bytes, the same thirdparty/reblue-XenosRecomp uses with NFSMW_RECOMP);
//   - declarations: the copy of the elements the object has inside (+8 count, +36 elements of 12 bytes).
//
// The engine's part (the lookup with memory, the declarations of the shader's vfetches, the shared and reused host
// shaders, the destruction that tells the fast path) is the base's, gpu/d3d/hooks/shader.cpp; here is only this game's:
// the registration of its shaders by their container (RegisterGuestShaderContainer) and of its declarations.
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <utility>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "renut_engine/gpu/backend/render_thread.h"
#include "imagen.h"
#include "nfsmw_d3d.h"
#include "seleccion.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/guest/resources.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/shader_library.h"

using namespace renut::gpu;

// imagen.h. The game's colour curve: each channel goes through a polynomial with Coeffs0..3 and a vignette is added.
// With Coeffs0 = (0, 1, 1, 1), Coeffs1..3 = 0 and the vignette at 0 the image comes out without the filter; the glow
// and the fades do not change. The radial blur weighs saturate((map.x + BlurParams.x) * depth + BlurParams.y *
// map.w), with the map from 0 to 1: with BlurParams = (-2, 0) that weight is 0.
namespace deko3d_nfsmw {

std::atomic<bool> g_imagen_activa{false};

namespace {

struct PaseImagen {
  u64 huella;
  int coeffs0, vineta, desenfoque;  // registers of the pixel constants; -1: it does not have it
  bool resplandor = false;          // the bright pass: its mode is in c0.y
};
constexpr PaseImagen kPases[] = {
    {0x19C0C358044A29BFull, 6, 1, 5},   // p_000139, the race's VisualTreatment
    {0x0913C1A98DC608E8ull, 9, 2, 8},   // p_000140, with depth of field
    {0x472299F7823C20E8ull, 2, -1, -1}, // p_000010, the rear-view mirror
    {0xE849A9F6D3323B87ull, -1, -1, -1, true},  // p_000094, what shines: the sky's glow
};
// Each pass's game object (game thread, which makes the shaders and draws).
u32 g_objetos[std::size(kPases)] = {};

std::atomic<int> g_filtro{0};  // 0 original, 1 suave, 2 apagado
std::atomic<bool> g_sin_desenfoque{false};
std::atomic<int> g_resplandor{0};  // 0 original, 1 natural, 2 suave

int ModoFiltro(std::string_view v) { return v == "suave" ? 1 : v == "apagado" ? 2 : 0; }
int ModoResplandor(std::string_view v) { return v == "natural" ? 1 : v == "suave" ? 2 : 0; }
void Recalcular() {
  g_imagen_activa.store(g_filtro.load() != 0 || g_sin_desenfoque.load() || g_resplandor.load() != 0,
                        std::memory_order_relaxed);
}

// The notices come with the cvar registry's lock held: only atomics are touched.
void Vigilar() {
  static bool hecho = false;
  if (hecho)
    return;
  hecho = true;
  g_filtro = ModoFiltro(rex::cvar::GetFlagByName("nfsmw_tratamiento_visual"));
  g_sin_desenfoque = rex::cvar::GetFlagByName("nfsmw_nativo_sin_desenfoque") == "true";
  g_resplandor = ModoResplandor(rex::cvar::GetFlagByName("nfsmw_resplandor_cielo"));
  Recalcular();
  rex::cvar::RegisterChangeCallback("nfsmw_resplandor_cielo", [](std::string_view, std::string_view v) {
    g_resplandor = ModoResplandor(v);
    Recalcular();
  });
  rex::cvar::RegisterChangeCallback("nfsmw_tratamiento_visual", [](std::string_view, std::string_view v) {
    g_filtro = ModoFiltro(v);
    Recalcular();
  });
  rex::cvar::RegisterChangeCallback("nfsmw_nativo_sin_desenfoque", [](std::string_view, std::string_view v) {
    g_sin_desenfoque = v == "true" || v == "1";
    Recalcular();
  });
}

constexpr u32 kConstantesPs = u32(offsetof(d3d::Device, m_Constants) + offsetof(d3d::Constants, PixelShaderF));
constexpr u32 kPendientesPs = 0x18;  // m_Pending: one bit a group of four registers, 63 - group

}  // namespace

void NotarShaderImagen(u32 objeto, u64 huella) {
  Vigilar();
  for (size_t i = 0; i < std::size(kPases); ++i) {
    if (kPases[i].huella == huella) {
      g_objetos[i] = objeto;
      REXLOG_INFO("[imagen] pase {:016X}: objeto {:08X}", huella, objeto);
    } else if (g_objetos[i] == objeto) {
      g_objetos[i] = 0;  // another shader in the same memory
    }
  }
}

void ConstantesImagen::Cambiar(u32 registro, u32 componente, float valor) {
  const u32 offset = kConstantesPs + registro * 16 + componente * 4;
  previas_[cuantas_++] = {offset, d_.W(offset)};
  d_.SetW(offset, std::bit_cast<u32>(valor));
  grupos_ |= u64(1) << (63 - registro / 4);
}

void ConstantesImagen::Poner(u32 dev) {
  d_ = DispositivoEn(dev);
  if (!d_)
    return;
  const u32 ps = d_.W(d3d::kDeviceOffsetPixelShader);
  const PaseImagen *pase = nullptr;
  size_t n = 0;
  for (; n < std::size(kPases); ++n) {
    if (ps && g_objetos[n] == ps) {
      pase = &kPases[n];
      break;
    }
  }
  if (!pase)
    return;
  const int filtro = g_filtro.load(std::memory_order_relaxed);
  const int resplandor = pase->resplandor ? g_resplandor.load(std::memory_order_relaxed) : 0;
  if (resplandor != 0)
    Cambiar(0, 1, 1000.0f + float(resplandor));
  if (filtro != 0 && pase->coeffs0 >= 0) {
    const float f = filtro == 2 ? 1.0f : 0.5f;
    for (u32 k = 0; k < 4; ++k) {
      for (u32 i = 0; i < 4; ++i) {
        const float v = d_.F(kConstantesPs + (u32(pase->coeffs0) + k) * 16 + i * 4);
        const float neutro = k == 0 && i != 0 ? 1.0f : 0.0f;
        Cambiar(u32(pase->coeffs0) + k, i, v + (neutro - v) * f);
      }
    }
    if (pase->vineta >= 0)
      Cambiar(u32(pase->vineta), 0, d_.F(kConstantesPs + u32(pase->vineta) * 16) * (1.0f - f));
  }
  if (g_sin_desenfoque.load(std::memory_order_relaxed) && pase->desenfoque >= 0) {
    Cambiar(u32(pase->desenfoque), 0, -2.0f);
    Cambiar(u32(pase->desenfoque), 1, 0.0f);
  }
  if (cuantas_)
    d_.SetQ(kPendientesPs, d_.Q(kPendientesPs) | grupos_);
  static u32 anotados = 0;
  if (cuantas_ && !(anotados & (1u << n))) {
    anotados |= 1u << n;
    REXLOG_INFO("[imagen] pase {:016X}: filtro {}, sin desenfoque {}, resplandor {}, {} valores cambiados", pase->huella,
                filtro, g_sin_desenfoque.load(), resplandor, cuantas_);
  }
}

void ConstantesImagen::Quitar() {
  while (cuantas_) {
    --cuantas_;
    d_.SetW(previas_[cuantas_].offset, previas_[cuantas_].antes);
  }
  d_.SetQ(kPendientesPs, d_.Q(kPendientesPs) | grupos_);
}

}  // namespace deko3d_nfsmw

namespace {

// The game's declarations, by the object's address. Render thread (State().mutex).
std::unordered_map<u32, std::unique_ptr<VertexDeclarationRecord>> g_declaraciones_juego;

// The object of CreateVertexDeclaration (8259C470): +4 references, +8 element count, +12 the highest stream, +16..+31
// a byte a stream (0xFF those used), +36 the copied elements (12 bytes each, without D3DDECL_END).
constexpr u32 kDeclaracionCuenta = 8;
constexpr u32 kDeclaracionElementos = 36;
constexpr u32 kDeclaracionMaxElementos = 64;

// The host side of a shader the game has just made in `objeto` from `contenedor`.
void RegistrarShader(u32 objeto, u32 contenedor_va, bool pixel) {
  if (!objeto)
    return;
  const auto *contenedor = GuestPtr<const uint8_t>(contenedor_va);
  const auto *cabecera = GuestPtr<const d3d::ShaderContainer>(contenedor_va);
  if (!contenedor || !cabecera)
    return;
  const u32 flags = cabecera->flags;
  const u32 virtual_size = cabecera->virtualSize;
  const u32 physical_size = cabecera->physicalSize;
  if ((flags & 0xFFFFFF00u) != d3d::kShaderContainerFlags2005 || ((flags & 1) != 0) == pixel ||
      virtual_size < sizeof(d3d::ShaderContainer) || virtual_size > 0x10000 || physical_size == 0 ||
      physical_size > 0x100000) {
    RGPU_ERROR("Deko3D-NFSMW: Create{}Shader {:08X}: no hay contenedor de 2005 en {:08X} (flags {:08X})",
               pixel ? "Pixel" : "Vertex", objeto, contenedor_va, flags);
    return;
  }
  // The 2005 container is contiguous (virtual and physical parts) where the game passes it to the creation.
  RegisterGuestShaderContainer(objeto, contenedor, pixel);
  if (pixel)
    deko3d_nfsmw::NotarShaderImagen(objeto, HashShaderContainer(contenedor));
}

void RegistrarDeclaracion(u32 objeto) {
  const auto *bytes = GuestPtr<const u8>(objeto);
  if (!bytes)
    return;
  const u32 cuenta = *reinterpret_cast<const be_u32 *>(bytes + kDeclaracionCuenta);
  if (cuenta > kDeclaracionMaxElementos) {
    RGPU_ERROR("Deko3D-NFSMW: declaración {:08X} con {} elementos", objeto, cuenta);
    return;
  }
  auto declaracion = std::make_shared<VertexDeclarationRecord>();
  declaracion->self_va = objeto;
  const auto *elementos = reinterpret_cast<const GuestVertexElement *>(bytes + kDeclaracionElementos);
  // The object has `cuenta` elements without the D3DDECL_END (CreateVertexDeclaration 8259C470 copies them up to
  // Stream 0xFF): an unused element is skipped, it does not end the list.
  for (u32 i = 0; i < cuenta; ++i) {
    if (u32(elementos[i].Stream) == 0xFF || u32(elementos[i].Type) == kDeclTypeUnused)
      continue;
    declaracion->elements.push_back(elementos[i]);
  }
  BuildDeclarationLayout(*declaracion);
  render_thread::Queue([objeto, declaracion] {
    ForgetVertexDeclarationLocked(objeto);
    auto &registro = g_declaraciones_juego[objeto];
    // The base's fast path may hold the earlier record (as DestroyVertexDeclarationRecord).
    if (registro)
      InvalidateFastDrawForRecordLocked(registro.get());
    registro = std::make_unique<VertexDeclarationRecord>(std::move(*declaracion));
  });
}

}  // namespace

namespace renut::gpu {

// The game's declaration at `va` (render/draw.cpp, GuestDeclarationLocked, looks for it so). State().mutex.
const VertexDeclarationRecord *FindVertexDeclarationLocked(u32 va) {
  auto it = g_declaraciones_juego.find(va);
  return it != g_declaraciones_juego.end() ? it->second.get() : nullptr;
}

}  // namespace renut::gpu

DK_NFSMW_ORIGINAL(sub_8259BC90);
DK_NFSMW_ORIGINAL(sub_8259C038);
DK_NFSMW_ORIGINAL(sub_8259C470);

// D3DPixelShader *CreatePixelShader(const DWORD *pFunction) [8259BC90]
DK_NFSMW_GANCHO_CRUDO(sub_8259BC90) {
  const u32 contenedor = ctx.r3.u32;
  __imp__sub_8259BC90(ctx, base);
  RegistrarShader(ctx.r3.u32, contenedor, true);
}

// D3DVertexShader *CreateVertexShader(const DWORD *pFunction) [8259C038]
DK_NFSMW_GANCHO_CRUDO(sub_8259C038) {
  const u32 contenedor = ctx.r3.u32;
  __imp__sub_8259C038(ctx, base);
  RegistrarShader(ctx.r3.u32, contenedor, false);
}

// D3DVertexDeclaration *CreateVertexDeclaration(const D3DVERTEXELEMENT9 *pVertexElements) [8259C470]
DK_NFSMW_GANCHO_CRUDO(sub_8259C470) {
  __imp__sub_8259C470(ctx, base);
  RegistrarDeclaracion(ctx.r3.u32);
}
