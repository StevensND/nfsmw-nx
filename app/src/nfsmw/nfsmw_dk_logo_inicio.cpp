// nfsmw - the start screen (deko3d renderer only): the notice shown at every start, as Gears-NX's: who made the port, that
// it must not be sold, and that update tools and download sites have nothing to do with it. It stays until A, B or + is
// pressed; presses in its first 2.5 s do not count, so that it is read. "Press (A) to continue" then breathes
// (0 -> 1 -> 0 every 1.6 s). The text is drawn beforehand for 720 and 1080 lines (tools/switch/logo/generar_aviso.py).
//
// Why here and in this way: it is shown from NfsmwApp::OnPreSetup, BEFORE the SDK makes the window, the presenter and
// the game. With its own deko3d device, its core and its swapchain on the console's window, which it frees at the
// end: it shares nothing with the SDK's presenter (neither its paint modes nor its locks) and the game does not run
// yet, so it is a real pause. As no other loop attends to the system's messages yet, this one does (appletMainLoop):
// the focus is up to date before each image; with HOME or an applet in front the notice waits, and if the
// console asks for the program to close, it closes as the SDK does (windowed_app_main_switch.cpp:
// __nx_applet_exit_mode = 1 and __libnx_exit, which asks the system to close it).
//
// Limits: dkSwapchainAcquireImage has no timeout and cannot be cancelled. If the system takes the focus away just
// between the check and the acquire, the wait lasts until the console returns an image: the same risk the game's
// presenter has at each image. And only the image's two large allocations have a way out without memory (the game
// starts without it); the device, the queue, the swapchain and the compiler's thread, as in the rest of the renderer,
// close the process if they fail (at the start, with almost all the memory free).

#include <rex/logging.h>
#include <rex/logging/api.h>

#include <switch.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "nfsmw_aviso_inicio_datos.h"
#include "nfsmw_dk_compilador.h"
#include "nfsmw_dk_nucleo.h"
#include "nfsmw_dk_presentador.h"

// libnx's application exit, the same one the SDK uses (windowed_app_main_switch.cpp).
extern "C" {
extern u32 __nx_applet_exit_mode;
NX_NORETURN void __libnx_exit(int rc);
}

namespace nfsmw::deko {
namespace {

// A rectangle with gl_VertexID (triangle strip): corners in clip space and their texture coordinates.
constexpr char kVs[] = R"(#version 460
layout(std140, binding = 0) uniform Rect { vec4 destino; vec4 origen; } r;
layout(location = 0) out vec2 v_uv;
void main() {
  vec2 t = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));
  gl_Position = vec4(mix(r.destino.xy, r.destino.zw, t), 0.0, 1.0);
  v_uv = mix(r.origen.xy, r.origen.zw, t);
}
)";
// The text's coverage (in R): the title in blue, the body in white and "Press (A) to continue" in grey, with its own
// opacity. v.x: the whole's; v.y: the last line's; v.z and v.w: where the title ends and where that line starts.
constexpr char kFs[] = R"(#version 460
layout(std140, binding = 0) uniform Aviso { vec4 v; } a;
layout(binding = 0) uniform sampler2D letra;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o;
void main() {
  float g = texture(letra, v_uv).r * a.v.x;
  vec3 color = vec3(1.0);
  if (v_uv.y < a.v.z) color = vec3(0.157, 0.510, 1.0);
  if (v_uv.y > a.v.w) { color = vec3(0.784, 0.808, 0.831); g *= a.v.y; }
  o = vec4(color, g);
}
)";

constexpr float kEntrada = 0.4f, kSalida = 0.3f;
constexpr float kMinimo = 2.5f;  // before this, a press does not close it

float Suave(float x) {
  x = std::clamp(x, 0.0f, 1.0f);
  return x * x * (3.0f - 2.0f * x);
}

float OpacidadPulsa(float t) { return t < kMinimo ? 0.0f : 0.5f - 0.5f * std::cos(6.2831853f * (t - kMinimo) / 1.6f); }

uint64_t AhoraNs() { return armTicksToNs(armGetSystemTick()); }

// Every system message there is (appletMainLoop only attends to one a call), without waiting. false if one asks for
// the program to close. No other loop attends to them yet: the SDK's message hook is already set and
// appletProcessMessage calls it, so the SDK sees the changes of focus and mode as if it attended to them.
bool AtenderMensajes() {
  u32 mensaje = 0;
  while (R_SUCCEEDED(appletGetMessage(&mensaje))) {
    if (!appletProcessMessage(mensaje)) {
      return false;
    }
  }
  return true;
}

class Pantalla {
 public:
  ~Pantalla() {
    if (dispositivo_.dispositivo()) {
      cadena_.Destruir();
      dispositivo_.EsperarInactiva();
      nucleo_.Destruir();
      if (bloque_) {
        dispositivo_.DestruirBloque(bloque_);
      }
      dispositivo_.Destruir();
    }
    std::free(memoria_);  // after its block is destroyed
  }

  // false: it cannot be shown (and the game starts without it).
  bool Preparar() {
    dispositivo_.Crear(false);
    Compilador compilador;
    const Compilador::Resultado vs = compilador.Compilar(true, kVs);
    const Compilador::Resultado fs = compilador.Compilar(false, kFs);
    if (!vs.ok || !fs.ok) {
      REXLOG_WARN("[deko3d] pantalla de inicio: los shaders no compilan ({}{}); se arranca sin ella", vs.log, fs.log);
      return false;
    }
    ConfigNucleo config;
    config.ranuras = 3;
    config.mb_subida = 1;
    config.kb_comandos = 64;
    config.mb_codigo = 1;
    config.mb_trozo_imagenes = 1;
    config.descriptores_imagen = 1;
    config.descriptores_sampler = 1;
    config.kb_consultas = 4;
    nucleo_.Crear(dispositivo_, config);
    if (!nucleo_.CargarShader(vs_, vs.dksh, "aviso_vs") || !nucleo_.CargarShader(fs_, fs.dksh, "aviso_fs")) {
      return false;
    }
    if (!CrearImagen()) {
      return false;
    }
    cadena_.Crear(dispositivo_, aviso_.ancho, aviso_.alto, 0, nullptr);  // the console's window
    return cadena_.creada();
  }

  // Returns true if the console asked for the program to close.
  bool Mostrar() {
    hidInitialize();  // counted: the SDK opens and configures it later on its own
    padConfigureInput(4, HidNpadStyleSet_NpadStandard);
    PadState mando;
    padInitializeAny(&mando);
    const uint64_t inicio = AhoraNs();
    const auto segundos = [&] { return float(double(AhoraNs() - inicio) / 1e9); };
    uint32_t imagenes = 0;
    float cierre = -1.0f;  // when it was pressed
    bool salir = false;
    for (;;) {
      // The system's messages and the focus, up to date, before each image.
      if (!AtenderMensajes()) {
        salir = true;
        break;
      }
      if (appletGetFocusState() != AppletFocusState_InFocus) {
        svcSleepThread(50'000'000);  // HOME or an applet in front: the notice waits
        continue;
      }
      padUpdate(&mando);
      const float t = segundos();
      if (cierre < 0.0f && t >= kMinimo &&
          (padGetButtonsDown(&mando) & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Plus))) {
        cierre = t;
      }
      const float salida = cierre < 0.0f ? 1.0f : 1.0f - (t - cierre) / kSalida;
      if (salida <= 0.0f) {
        Pintar(0.0f, 0.0f);  // the last one, black
        ++imagenes;
        break;
      }
      const uint64_t antes = AhoraNs();
      Pintar(Suave(t / kEntrada) * Suave(salida), OpacidadPulsa(t));
      ++imagenes;
      const uint64_t gastado = AhoraNs() - antes;  // about 60 images a second
      if (gastado < 16'600'000) {
        svcSleepThread(int64_t(16'600'000 - gastado));
      }
    }
    hidExit();
    REXLOG_INFO("[deko3d] aviso de inicio: {:.1f} s, {} imagenes{}", segundos(), imagenes,
                salir ? " (la consola pidio cerrar)" : "");
    return salir;
  }

 private:
  bool CrearImagen() {
    const uint32_t bytes = aviso_.ancho * aviso_.alto;
    DkImageLayoutMaker m;
    dkImageLayoutMakerDefaults(&m, dispositivo_.dispositivo());
    m.format = DkImageFormat_R8_Unorm;
    m.dimensions[0] = aviso_.ancho;
    m.dimensions[1] = aviso_.alto;
    DkImageLayout disposicion;
    dkImageLayoutInitialize(&disposicion, &m);
    const uint32_t alinear = DK_MEMBLOCK_ALIGNMENT - 1;
    const uint32_t bytes_temporal = (bytes + alinear) & ~alinear;
    const uint32_t bytes_imagen = (uint32_t(dkImageLayoutGetSize(&disposicion)) + alinear) & ~alinear;
    // dkMemBlockCreate does not return an error without memory, it closes the process: the two blocks go over memory
    // allocated here (aligned_alloc returns nullptr if there is no room).
    void* temporal_memoria = std::aligned_alloc(DK_MEMBLOCK_ALIGNMENT, bytes_temporal);
    memoria_ = std::aligned_alloc(DK_MEMBLOCK_ALIGNMENT, bytes_imagen);
    if (!temporal_memoria || !memoria_) {
      std::free(temporal_memoria);
      REXLOG_WARN("[deko3d] pantalla de inicio: sin memoria; se arranca sin ella");
      return false;
    }
    DkMemBlock temporal = dispositivo_.CrearBloqueSobre(
        temporal_memoria, bytes_temporal, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, "aviso (subida)");
    uint8_t* cpu = static_cast<uint8_t*>(dkMemBlockGetCpuAddr(temporal));
    uint32_t escritos = 0;
    for (size_t i = 0; i + 1 < aviso_.bytes && escritos < bytes; i += 2) {
      const uint32_t n = std::min<uint32_t>(uint32_t(aviso_.tramos[i + 1]) + 1, bytes - escritos);
      std::memset(cpu + escritos, aviso_.tramos[i], n);
      escritos += n;
    }
    if (escritos != bytes) {
      dispositivo_.DestruirBloque(temporal);
      std::free(temporal_memoria);
      return false;
    }
    bloque_ = dispositivo_.CrearBloqueSobre(memoria_, bytes_imagen,
                                                 DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image, "aviso");
    dkImageInitialize(&imagen_, &disposicion, bloque_, 0);
    nucleo_.EmpezarTrabajo(++trabajo_);
    DkCmdBuf c = nucleo_.comandos();
    DkImageView v;
    dkImageViewDefaults(&v, &imagen_);
    const DkCopyBuf origen = {dkMemBlockGetGpuAddr(temporal), aviso_.ancho, bytes};
    const DkImageRect rect = {0, 0, 0, aviso_.ancho, aviso_.alto, 1};
    dkCmdBufCopyBufferToImage(c, &origen, &v, &rect, 0);
    DkImageDescriptor imagen;
    dkImageDescriptorInitialize(&imagen, &v, false, false);
    dkCmdBufPushData(c, nucleo_.DescriptoresImagen(), &imagen, sizeof(imagen));
    DkSampler s;
    dkSamplerDefaults(&s);
    s.minFilter = s.magFilter = DkFilter_Linear;
    s.wrapMode[0] = s.wrapMode[1] = s.wrapMode[2] = DkWrapMode_ClampToEdge;
    DkSamplerDescriptor sampler;
    dkSamplerDescriptorInitialize(&sampler, &s);
    dkCmdBufPushData(c, nucleo_.DescriptoresSampler(), &sampler, sizeof(sampler));
    dkCmdBufBarrier(c, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
    nucleo_.TerminarTrabajo();
    nucleo_.EsperarGpu();  // the temporary one can go now
    dispositivo_.DestruirBloque(temporal);
    std::free(temporal_memoria);
    return true;
  }

  // The whole screen black and the text over it, which fills it (an image of the same size).
  void Pintar(float opacidad, float pulsa) {
    const int imagen = cadena_.Adquirir();
    const uint32_t ancho = cadena_.ancho(), alto = cadena_.alto();
    nucleo_.EmpezarTrabajo(++trabajo_);
    DkCmdBuf c = nucleo_.comandos();
    nucleo_.BindDescriptores();
    nucleo_.InvalidarCodigoSiHaceFalta();
    DkImageView vista;
    dkImageViewDefaults(&vista, &cadena_.Imagen(imagen));
    dkCmdBufBindRenderTarget(c, &vista, nullptr);
    const DkViewport vp = {0, 0, float(ancho), float(alto), 0, 1};
    const DkScissor tijera = {0, 0, ancho, alto};
    dkCmdBufSetViewports(c, 0, &vp, 1);
    dkCmdBufSetScissors(c, 0, &tijera, 1);
    dkCmdBufClearColorFloat(c, 0, DkColorMask_RGBA, 0, 0, 0, 1);
    if (opacidad > 0.0f) {
      const float rect[8] = {-1, 1, 1, -1, 0, 0, 1, 1};
      const float datos_fs[4] = {opacidad, pulsa, float(aviso_.titulo) / float(aviso_.alto),
                                 float(aviso_.pulsa) / float(aviso_.alto)};
      const Subida ubo_vs = nucleo_.Reservar(sizeof(rect), DK_UNIFORM_BUF_ALIGNMENT);
      const Subida ubo_fs = ubo_vs ? nucleo_.Reservar(sizeof(datos_fs), DK_UNIFORM_BUF_ALIGNMENT) : Subida{};
      if (ubo_vs && ubo_fs) {
        std::memcpy(ubo_vs.cpu, rect, sizeof(rect));
        std::memcpy(ubo_fs.cpu, datos_fs, sizeof(datos_fs));
        DkRasterizerState rs;
        dkRasterizerStateDefaults(&rs);
        rs.cullMode = DkFace_None;
        DkColorState cs;
        dkColorStateDefaults(&cs);
        dkColorStateSetBlendEnable(&cs, 0, true);
        DkColorWriteState cws;
        dkColorWriteStateDefaults(&cws);
        DkDepthStencilState ds;
        dkDepthStencilStateDefaults(&ds);
        ds.depthTestEnable = false;
        ds.depthWriteEnable = false;
        DkBlendState bs;
        dkBlendStateDefaults(&bs);
        bs.srcColorBlendFactor = DkBlendFactor_SrcAlpha;
        bs.dstColorBlendFactor = DkBlendFactor_InvSrcAlpha;
        bs.srcAlphaBlendFactor = DkBlendFactor_One;
        bs.dstAlphaBlendFactor = DkBlendFactor_InvSrcAlpha;
        dkCmdBufBindRasterizerState(c, &rs);
        dkCmdBufBindColorState(c, &cs);
        dkCmdBufBindColorWriteState(c, &cws);
        dkCmdBufBindDepthStencilState(c, &ds);
        dkCmdBufBindBlendState(c, 0, &bs);
        dkCmdBufBindVtxAttribState(c, nullptr, 0);
        dkCmdBufBindVtxBufferState(c, nullptr, 0);
        const DkShader* par[] = {&vs_, &fs_};
        dkCmdBufBindShaders(c, DkStageFlag_GraphicsMask, par, 2);
        dkCmdBufBindUniformBuffer(c, DkStage_Vertex, 0, ubo_vs.gpu, sizeof(rect));
        dkCmdBufBindUniformBuffer(c, DkStage_Fragment, 0, ubo_fs.gpu, sizeof(datos_fs));
        const DkResHandle h = dkMakeTextureHandle(0, 0);
        dkCmdBufBindTextures(c, DkStage_Fragment, 0, &h, 1);
        dkCmdBufDraw(c, DkPrimitive_TriangleStrip, 4, 1, 0, 0);
      }
    }
    nucleo_.TerminarTrabajo();
    cadena_.Presentar(imagen);
  }

  // On the TV, the 1080-line one.
  const aviso_inicio::Imagen& aviso_ =
      appletGetOperationMode() == AppletOperationMode_Console ? aviso_inicio::k1080 : aviso_inicio::k720;
  Dispositivo dispositivo_;
  Nucleo nucleo_;
  Presentacion cadena_;
  DkShader vs_{}, fs_{};
  DkMemBlock bloque_ = nullptr;
  void* memoria_ = nullptr;  // the memory of bloque_ (aligned_alloc)
  DkImage imagen_{};
  uint64_t trabajo_ = 0;
};

}  // namespace

void PantallaDeInicio() {
  // The core's lines (device, blocks, uam, errors) to the game's log, as the provider does later.
  FijarRegistro([](const char* linea) { REXLOG_INFO("{}", linea); }, [] { rex::FlushLogging(); });
  bool salir = false;
  {
    Pantalla pantalla;
    if (pantalla.Preparar()) {
      salir = pantalla.Mostrar();
    }
  }  // everything is freed here (swapchain, core, blocks and device), before the SDK makes its own
  if (salir) {
    // The console asked for the program to close before anything started: as the SDK closes it.
    REXLOG_INFO("Switch: exiting process (0) desde la pantalla de inicio");
    rex::FlushLogging();
    std::fflush(nullptr);
    __nx_applet_exit_mode = 1;
    __libnx_exit(0);
  }
}

}  // namespace nfsmw::deko
