// nfsmw - the performance panels (see nfsmw_panel_perfil.h).

#include "nfsmw_panel_perfil.h"

#include "nfsmw_menu_ajustes.h"

#include <rex/cvar.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/overlay/debug_overlay.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#if REX_PLATFORM_SWITCH
#include <switch.h>
extern "C" size_t RexSwitchPerfListaHilos(u32* handles, char (*nombres)[32], size_t max);
#endif

REXCVAR_DECLARE(bool, nfsmw_menu_antiguo);

namespace nfsmw::panel_perfil {
namespace {

using Reloj = std::chrono::steady_clock;

std::atomic<bool> g_abierto{false};

// The game's last 256 frames, for the pacing. Only written with the panels open.
constexpr size_t kFotogramas = 256;
std::array<std::atomic<float>, kFotogramas> g_fotogramas{};
std::atomic<uint32_t> g_fotograma_indice{0};
std::atomic<int64_t> g_ultimo_fotograma_ns{0};
std::atomic<int64_t> g_ultima_presentacion_ns{0};
std::atomic<float> g_app_ms{0.0f};
std::atomic<float> g_present_ms{0.0f};
std::atomic<float> g_gpu_ms{0.0f};
std::atomic<float> g_render_ms{0.0f};

int64_t AhoraNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Reloj::now().time_since_epoch()).count();
}

// The series of the graph and the table.
enum Serie { kApp, kUpdate, kDraw, kGpu, kPresent, kSeries };
struct DatosSerie {
  const char* nombre;
  ImU32 color;
};
const DatosSerie kDatos[kSeries] = {
    {"Application", IM_COL32(230, 237, 245, 255)},
    {"Update (game thread CPU)", IM_COL32(111, 183, 238, 255)},
    {"Draw (render thread)", IM_COL32(240, 163, 90, 255)},
    {"GPU Frame", IM_COL32(122, 203, 115, 255)},
    {"Present", IM_COL32(238, 122, 184, 255)},
};
constexpr int kHistoria = 240;

struct Hilo {
  std::string nombre;
  double cpu = 0.0;
  int nucleo = 0;
};

struct Ventana {
  const char* id;
  float base;   // width at which the text is at scale 1
  float x, y;   // as a fraction of the screen
  float ancho;  // in logical pixels
  bool colocar = true;
};

class PanelesDialog final : public rex::ui::ImGuiDialog {
 public:
  PanelesDialog(rex::ui::ImGuiDrawer* drawer, std::filesystem::path config)
      : ImGuiDialog(drawer), fichero_(config.parent_path() / "paneles_perfil.txt") {
    Cargar();
    g_ultimo_fotograma_ns.store(0, std::memory_order_relaxed);
    g_ultima_presentacion_ns.store(0, std::memory_order_relaxed);
    g_abierto.store(true, std::memory_order_relaxed);
    rex::ui::MarkDebugOverlay(1);  // the driver does not give the game L, R or the sticks while L and R are held
  }
  ~PanelesDialog() override {
    rex::ui::MarkDebugOverlay(-1);
    g_abierto.store(false, std::memory_order_relaxed);
    Guardar();
  }

 protected:
  void OnDraw(ImGuiIO& io) override {
    Muestrear(io);
    ImFont* fuente = menu::FuenteDelMenu();
    if (fuente) {
      ImGui::PushFont(fuente, fuente->LegacySize);
    }
    MoverConElMando(io);
    Esquina(ventanas_[0], io);
    bool abierto = true;
    Principal(ventanas_[1], io, &abierto);
    Detalle(ventanas_[2], io);
    if (fuente) {
      ImGui::PopFont();
    }
    if (!abierto) {
      rex::ui::RequestCloseDebugOverlay();
    }
    if (sucio_ && ImGui::GetTime() - ultimo_cambio_ > 1.0) {
      sucio_ = false;
      Guardar();
    }
  }

 private:
  static constexpr ImGuiWindowFlags kPasivas = ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                                               ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                               ImGuiWindowFlags_NoResize;

  void Cargar() {
    if (std::FILE* f = std::fopen(fichero_.string().c_str(), "r")) {
      for (Ventana& v : ventanas_) {
        float x, y, a;
        if (std::fscanf(f, "%f %f %f", &x, &y, &a) == 3) {
          v.x = x;
          v.y = y;
          v.ancho = a;
        }
      }
      std::fclose(f);
    }
  }
  void Guardar() {
    if (std::FILE* f = std::fopen(fichero_.string().c_str(), "w")) {
      for (const Ventana& v : ventanas_) {
        std::fprintf(f, "%.4f %.4f %.1f\n", v.x, v.y, v.ancho);
      }
      std::fclose(f);
    }
  }
  void Cambiado() {
    sucio_ = true;
    ultimo_cambio_ = ImGui::GetTime();
  }

  void Muestrear(ImGuiIO& io) {
    const float app = g_app_ms.load(std::memory_order_relaxed);
    const float juego = float(cpu_juego_) * 0.01f * MediaDe(kApp);
    const float valores[kSeries] = {app, juego, g_render_ms.load(std::memory_order_relaxed),
                                    g_gpu_ms.load(std::memory_order_relaxed), g_present_ms.load(std::memory_order_relaxed)};
    for (int s = 0; s < kSeries; ++s) {
      historia_[s][size_t(indice_)] = valores[s];
    }
    indice_ = (indice_ + 1) % kHistoria;
    if (llenos_ < kHistoria) {
      ++llenos_;
    }
    tiempo_ritmo_ += io.DeltaTime;
    if (tiempo_ritmo_ >= 0.5f) {
      tiempo_ritmo_ = 0.0f;
      CalcularRitmo();
      CalcularHilos();
    }
  }

  float ActualDe(int s) const { return historia_[s][size_t((indice_ + kHistoria - 1) % kHistoria)]; }
  float MediaDe(int s) const {
    if (llenos_ == 0) {
      return 0.0f;
    }
    float suma = 0.0f;
    for (int i = 0; i < llenos_; ++i) {
      suma += historia_[s][size_t(i)];
    }
    return suma / float(llenos_);
  }

  void CalcularRitmo() {
    orden_.clear();
    for (const auto& f : g_fotogramas) {
      const float ms = f.load(std::memory_order_relaxed);
      if (ms > 0.0f) {
        orden_.push_back(ms);
      }
    }
    if (orden_.empty()) {
      return;
    }
    std::sort(orden_.begin(), orden_.end());
    mejor_ = orden_.front();
    peor_ = orden_.back();
    mediana_ = orden_[orden_.size() / 2];
    double suma = 0.0;
    int tirones = 0;
    vblanks_.fill(0);
    for (const float ms : orden_) {
      suma += ms;
      tirones += ms > 2.0f * mediana_ ? 1 : 0;
      const int v = std::clamp(int(std::lround(ms / (1000.0f / 60.0f))), 1, 5);
      ++vblanks_[size_t(v - 1)];
    }
    media_ = float(suma / double(orden_.size()));
    tirones_ = tirones;
    // 1 % low: the mean of the slowest 1 %.
    const size_t lentos = std::max<size_t>(1, orden_.size() / 100);
    double suma_lentos = 0.0;
    for (size_t i = 0; i < lentos; ++i) {
      suma_lentos += orden_[orden_.size() - 1 - i];
    }
    bajo_ = float(suma_lentos / double(lentos));
  }

  void CalcularHilos() {
#if REX_PLATFORM_SWITCH
    u32 handles[kMaxHilos];
    char nombres[kMaxHilos][32];
    const size_t n = RexSwitchPerfListaHilos(handles, nombres, kMaxHilos);
    const u64 ahora = armGetSystemTick();
    const double pasados = double(ahora - tick_anterior_);
    const bool valido = tick_anterior_ != 0 && pasados > 0.0;
    tick_anterior_ = ahora;
    hilos_.clear();
    cpu_proceso_ = 0.0;
    for (size_t i = 0; i < n; ++i) {
      u64 ticks = 0;
      if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, handles[i], UINT64_MAX))) {
        continue;
      }
      u64 por_nucleo[4] = {};
      int nucleo = 0;
      double mejor = -1.0;
      for (int c = 0; c < 4; ++c) {
        svcGetInfo(&por_nucleo[c], InfoType_ThreadTickCount, handles[i], u64(c));
        const u64 antes = handles[i] == antes_handle_[i] ? antes_nucleo_[i][c] : por_nucleo[c];
        const double delta = por_nucleo[c] >= antes ? double(por_nucleo[c] - antes) : 0.0;
        if (delta > mejor) {
          mejor = delta;
          nucleo = c;
        }
        antes_nucleo_[i][c] = por_nucleo[c];
      }
      const bool mismo = handles[i] == antes_handle_[i];
      const u64 antes = mismo ? antes_ticks_[i] : ticks;
      antes_handle_[i] = handles[i];
      antes_ticks_[i] = ticks;
      if (!valido || !mismo || ticks < antes) {
        continue;
      }
      const double cpu = double(ticks - antes) * 100.0 / pasados;
      cpu_proceso_ += cpu;
      if (std::strstr(nombres[i], "Main XThread")) {
        cpu_juego_ = cpu;
      }
      if (cpu >= 0.5) {
        hilos_.push_back({nombres[i][0] ? nombres[i] : "(no name)", cpu, nucleo});
      }
    }
    std::sort(hilos_.begin(), hilos_.end(), [](const Hilo& a, const Hilo& b) { return a.cpu > b.cpu; });
#endif
  }

  // With the console docked there is no touch screen. L + R + right stick moves the chosen panel, L + R + left stick
  // up and down changes its size, and L + R + pressing the right stick chooses the next.
  void MoverConElMando(ImGuiIO& io) {
    modo_mover_ = ImGui::IsKeyDown(ImGuiKey_GamepadL1) && ImGui::IsKeyDown(ImGuiKey_GamepadR1);
    if (!modo_mover_) {
      return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadR3, false)) {
      elegida_ = (elegida_ + 1) % 3;
    }
    const auto analogico = [&io](ImGuiKey k) { return io.KeysData[k - ImGuiKey_NamedKey_BEGIN].AnalogValue; };
    const float dx = analogico(ImGuiKey_GamepadRStickRight) - analogico(ImGuiKey_GamepadRStickLeft);
    const float dy = analogico(ImGuiKey_GamepadRStickDown) - analogico(ImGuiKey_GamepadRStickUp);
    const float dz = analogico(ImGuiKey_GamepadLStickUp) - analogico(ImGuiKey_GamepadLStickDown);
    Ventana& v = ventanas_[size_t(elegida_)];
    if (dx != 0.0f || dy != 0.0f) {
      const float paso = 0.4f * io.DisplaySize.y * io.DeltaTime;
      v.x += dx * paso / io.DisplaySize.x;
      v.y += dy * paso / io.DisplaySize.y;
      v.colocar = true;
      Cambiado();
    }
    if (dz != 0.0f) {
      v.ancho *= 1.0f + dz * 0.3f * io.DeltaTime;
      Cambiado();
    }
  }

  // What the three share: size by width (the height comes from the content, so nothing is cut), always inside the
  // screen, draggable and with their triangle to resize, which also works with the finger.
  bool Empezar(Ventana& v, const char* titulo, ImGuiIO& io, ImGuiWindowFlags marcas, bool* abierto) {
    v.ancho = std::clamp(v.ancho, v.base * 0.55f, std::min(v.base * 1.8f, io.DisplaySize.x));
    ImGui::SetNextWindowSize(ImVec2(v.ancho, 0.0f), ImGuiCond_Always);
    if (v.colocar) {
      ImGui::SetNextWindowPos(ImVec2(v.x * io.DisplaySize.x, v.y * io.DisplaySize.y), ImGuiCond_Always);
      v.colocar = false;
    }
    const bool elegida = modo_mover_ && &v == &ventanas_[size_t(elegida_)];
    if (elegida) {
      ImGui::PushStyleColor(ImGuiCol_TitleBg, ImVec4(0.94f, 0.55f, 0.13f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_TitleBgActive, ImVec4(0.94f, 0.55f, 0.13f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.94f, 0.55f, 0.13f, 1.0f));
    }
    const bool visible = ImGui::Begin(titulo, abierto, marcas);
    if (elegida) {
      ImGui::PopStyleColor(3);
    }
    ImGui::SetWindowFontScale(v.ancho / v.base * 0.74f);
    return visible;
  }

  void Terminar(Ventana& v, ImGuiIO& io) {
    const ImVec2 pos = ImGui::GetWindowPos();
    const ImVec2 tam = ImGui::GetWindowSize();
    // The triangle at the bottom right. The area is the size of a finger, without clipping (the window's inner clip
    // took the edge away from it), and without eating up a small panel.
    const float lado = 24.0f;
    const float zona = std::min(52.0f, std::min(tam.x, tam.y) * 0.5f);
    const ImVec2 esquina(pos.x + tam.x, pos.y + tam.y);
    ImGui::PushClipRect(pos, esquina, false);
    ImGui::SetCursorScreenPos(ImVec2(esquina.x - zona, esquina.y - zona));
    // Not counted as content: otherwise the window's automatic height would grow at each frame.
    ImGuiWindow* ventana = ImGui::GetCurrentWindow();
    const ImVec2 maximo = ventana->DC.CursorMaxPos;
    ImGui::InvisibleButton("##tamano", ImVec2(zona, zona));
    ventana->DC.CursorMaxPos = maximo;
    const bool arrastrando = ImGui::IsItemActive();
    if (arrastrando) {
      // At half speed, for precision with the finger.
      v.ancho += io.MouseDelta.x * 0.5f;
      Cambiado();
    }
    const ImU32 color = arrastrando ? IM_COL32(240, 140, 34, 255) : IM_COL32(52, 120, 214, 230);
    ImGui::GetWindowDrawList()->AddTriangleFilled(ImVec2(esquina.x - lado, esquina.y), esquina,
                                                  ImVec2(esquina.x, esquina.y - lado), color);
    ImGui::PopClipRect();
    // The exact size while it changes, with the finger or the stick.
    const bool elegida = modo_mover_ && &v == &ventanas_[size_t(elegida_)];
    if (arrastrando || elegida) {
      char texto[16];
      std::snprintf(texto, sizeof(texto), "%.0f%%", v.ancho / v.base * 100.0f);
      ImDrawList* encima = ImGui::GetForegroundDrawList();
      const ImVec2 medida = ImGui::CalcTextSize(texto);
      const ImVec2 sitio(std::max(pos.x, esquina.x - medida.x - 30.0f), esquina.y - medida.y - 6.0f);
      encima->AddRectFilled(ImVec2(sitio.x - 4.0f, sitio.y - 2.0f), ImVec2(sitio.x + medida.x + 4.0f, sitio.y + medida.y + 2.0f),
                            IM_COL32(240, 140, 34, 255));
      encima->AddText(sitio, IM_COL32(0, 0, 0, 255), texto);
    }
    // Kept as a fraction, and whole inside the screen: also when going from handheld to the TV.
    const float x = std::clamp(pos.x, 0.0f, std::max(0.0f, io.DisplaySize.x - tam.x));
    const float y = std::clamp(pos.y, 0.0f, std::max(0.0f, io.DisplaySize.y - tam.y));
    if (x != pos.x || y != pos.y) {
      ImGui::SetWindowPos(ImVec2(x, y));
    }
    const float fx = x / io.DisplaySize.x;
    const float fy = y / io.DisplaySize.y;
    // With a placement pending (Reset Layout) the requested coordinates win, not where it is now.
    if (!v.colocar && (std::abs(fx - v.x) > 0.0005f || std::abs(fy - v.y) > 0.0005f)) {
      v.x = fx;
      v.y = fy;
      Cambiado();
    }
    ImGui::End();
  }

  void Esquina(Ventana& v, ImGuiIO& io) {
    ImGui::SetNextWindowBgAlpha(0.35f);
    if (Empezar(v, "##esquina", io, kPasivas | ImGuiWindowFlags_NoTitleBar, nullptr)) {
      const ImVec4 rojo(1.0f, 0.3f, 0.3f, 1.0f);
      const float app = MediaDe(kApp);
      ImGui::TextColored(rojo, "%.0f FPS", app > 0.0f ? 1000.0f / app : 0.0f);
      ImGui::TextColored(rojo, "cpu %.1fms", MediaDe(kUpdate));
      ImGui::TextColored(rojo, "render %.1fms", MediaDe(kDraw));
      ImGui::TextColored(rojo, "gpu %.1fms", MediaDe(kGpu));
    }
    Terminar(v, io);
  }

  void Grafica() {
    const float ancho = ImGui::GetContentRegionAvail().x;
    const float alto = ancho * 0.28f;
    const ImVec2 a = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(ancho, alto));
    ImDrawList* lista = ImGui::GetWindowDrawList();
    constexpr float kMaximo = 60.0f;
    const auto y_de = [&](float ms) { return a.y + alto - std::min(ms, kMaximo) / kMaximo * alto; };
    for (const float marca : {16.67f, 33.33f, 50.0f}) {
      const float y = y_de(marca);
      lista->AddLine(ImVec2(a.x, y), ImVec2(a.x + ancho, y), IM_COL32(60, 75, 95, 255));
      char t[8];
      std::snprintf(t, sizeof(t), "%.0f", marca);
      lista->AddText(ImVec2(a.x + 2.0f, y - ImGui::GetTextLineHeight()), IM_COL32(159, 176, 196, 255), t);
    }
    for (int s = kUpdate; s < kSeries; ++s) {
      ImVec2 anterior;
      for (int i = 0; i < llenos_; ++i) {
        const int j = (indice_ + kHistoria - llenos_ + i) % kHistoria;
        const ImVec2 p(a.x + ancho * float(i) / float(kHistoria - 1), y_de(historia_[s][size_t(j)]));
        if (i > 0) {
          lista->AddLine(anterior, p, kDatos[s].color);
        }
        anterior = p;
      }
    }
  }

  void Principal(Ventana& v, ImGuiIO& io, bool* abierto) {
    if (Empezar(v, "Profiler###perfil_principal", io, kPasivas, abierto)) {
      ImGui::TextUnformatted("Frame Time (ms)");
      Grafica();
      ImGui::Separator();
      for (int s = 0; s < kSeries; ++s) {
        const float ahora = ActualDe(s);
        const float media = MediaDe(s);
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kDatos[s].color));
        ImGui::Text("%-27s %7.2f ms  (avg %6.2f ms, %5.1f FPS)", kDatos[s].nombre, ahora, media,
                    media > 0.0f ? 1000.0f / media : 0.0f);
        ImGui::PopStyleColor();
      }
      ImGui::Separator();
      ImGui::TextUnformatted("Renderer: NFSMW-Deko3D (D3D level)");
#if REX_PLATFORM_SWITCH
      ImGui::Text("Device: NVIDIA Tegra X1 (deko3d) (%s)",
                  appletGetOperationMode() == AppletOperationMode_Console ? "docked" : "handheld");
#endif
      if (ImGui::CollapsingHeader("Thread CPU use")) {
        for (const Hilo& h : hilos_) {
          ImGui::Text("%-28.28s %5.1f%%  core %d", h.nombre.c_str(), h.cpu, h.nucleo);
        }
      }
      if (ImGui::Button("Reset Layout")) {
        const std::array<Ventana, 3> inicial = Iniciales();
        ventanas_ = inicial;
        Cambiado();
      }
    }
    Terminar(v, io);
  }

  void Detalle(Ventana& v, ImGuiIO& io) {
    if (Empezar(v, "Profiler (NFSMW)###perfil_detalle", io, kPasivas, nullptr)) {
      ImGui::Text("Frame pacing (last %d game frames): best %.1f ms, worst %.1f ms, median %.1f ms", int(orden_.size()), mejor_,
                  peor_, mediana_);
      ImGui::Text("  average %.1f FPS, 1%% low %.1f FPS, stutters (> 2x median): %d", media_ > 0.0f ? 1000.0f / media_ : 0.0f,
                  bajo_ > 0.0f ? 1000.0f / bajo_ : 0.0f, tirones_);
      const float total = std::max(1.0f, float(orden_.size()));
      ImGui::Text("  vblanks per frame:  1: %.0f%%  2: %.0f%%  3: %.0f%%  4: %.0f%%  5+: %.0f%%", vblanks_[0] * 100.0f / total,
                  vblanks_[1] * 100.0f / total, vblanks_[2] * 100.0f / total, vblanks_[3] * 100.0f / total,
                  vblanks_[4] * 100.0f / total);
      ImGui::Text("Process CPU (all threads): %.0f%% of one core, %.0f%% of the four", cpu_proceso_, cpu_proceso_ * 0.25);
      ImGui::Separator();
      ImGui::TextColored(ImVec4(0.44f, 0.72f, 0.93f, 1.0f), "Game thread on the CPU        %6.2f ms  (%.0f%%)", MediaDe(kUpdate), cpu_juego_);
      ImGui::TextColored(ImVec4(0.94f, 0.64f, 0.35f, 1.0f), "Render thread busy            %6.2f ms  (avg %.2f ms)", ActualDe(kDraw), MediaDe(kDraw));
      ImGui::TextColored(ImVec4(0.48f, 0.80f, 0.45f, 1.0f), "GPU busy                      %6.2f ms  (avg %.2f ms)", ActualDe(kGpu), MediaDe(kGpu));
    }
    Terminar(v, io);
  }

  std::filesystem::path fichero_;
  static std::array<Ventana, 3> Iniciales() {
    return {{{"esquina", 150.0f, 0.006f, 0.011f, 150.0f},
             {"principal", 560.0f, 0.555f, 0.018f, 560.0f},
             {"detalle", 760.0f, 0.012f, 0.56f, 760.0f}}};
  }
  std::array<Ventana, 3> ventanas_ = Iniciales();
  bool sucio_ = false;
  double ultimo_cambio_ = 0.0;
  bool modo_mover_ = false;
  int elegida_ = 0;
  std::array<std::array<float, kHistoria>, kSeries> historia_{};
  int indice_ = 0;
  int llenos_ = 0;
  float tiempo_ritmo_ = 0.0f;
  std::vector<float> orden_;
  float mejor_ = 0.0f, peor_ = 0.0f, mediana_ = 0.0f, media_ = 0.0f, bajo_ = 0.0f;
  int tirones_ = 0;
  std::array<int, 5> vblanks_{};
  std::vector<Hilo> hilos_;
  double cpu_proceso_ = 0.0;
  double cpu_juego_ = 0.0;
#if REX_PLATFORM_SWITCH
  static constexpr size_t kMaxHilos = 64;
  u64 tick_anterior_ = 0;
  u32 antes_handle_[kMaxHilos] = {};
  u64 antes_ticks_[kMaxHilos] = {};
  u64 antes_nucleo_[kMaxHilos][4] = {};
#endif
};

}  // namespace

void AnotarFotogramaJuego() {
  if (!g_abierto.load(std::memory_order_relaxed)) {
    return;
  }
  const int64_t ahora = AhoraNs();
  const int64_t antes = g_ultimo_fotograma_ns.exchange(ahora, std::memory_order_relaxed);
  if (antes != 0) {
    const float ms = float(ahora - antes) / 1.0e6f;
    g_app_ms.store(ms, std::memory_order_relaxed);
    const uint32_t i = g_fotograma_indice.fetch_add(1, std::memory_order_relaxed) % kFotogramas;
    g_fotogramas[i].store(ms, std::memory_order_relaxed);
  }
}

void AnotarPresentacion() {
  if (!g_abierto.load(std::memory_order_relaxed)) {
    return;
  }
  const int64_t ahora = AhoraNs();
  const int64_t antes = g_ultima_presentacion_ns.exchange(ahora, std::memory_order_relaxed);
  if (antes != 0) {
    g_present_ms.store(float(ahora - antes) / 1.0e6f, std::memory_order_relaxed);
  }
}

void AnotarGpu(double ms) { g_gpu_ms.store(float(ms), std::memory_order_relaxed); }
void AnotarHiloDeRender(double ms) { g_render_ms.store(float(ms), std::memory_order_relaxed); }

void Registrar() {
  rex::ui::RegisterOwnOverlay(
      [](rex::ui::ImGuiDrawer* drawer, const std::filesystem::path& config) -> std::unique_ptr<rex::ui::ImGuiDialog> {
        if (REXCVAR_GET(nfsmw_menu_antiguo)) {
          return nullptr;
        }
        return std::make_unique<PanelesDialog>(drawer, config);
      });
}

}  // namespace nfsmw::panel_perfil
