// nfsmw - on-screen audio panel (nfsmw_panel_audio). Off by default. It shows LIVE why the engine's acceleration
// layer (Ac) drops out on the console: rpm, mean of the rpm change (ctl+144, where the Ac gain comes from), volume
// and gain of the Ac and Dc voices, and the cuts (Ac below a quarter of Dc, the probe's own rule) with their length
// and the rpm before and after. And of the audio in general (Switch only): the frames missing when each audout buffer
// is filled, the saturated samples and the mix's peak.
//
// It only looks: the engine's probe (nfsmw_audio_motor_sonda.cpp) copies here what it already reads from the guest,
// with its own lock and only with the panel on; the panel writes nothing of the game's. It is drawn like banjo-nx's
// profiler (app/src/profiler/profiler_overlay.h): text and graphs with the window's draw list.
//
// Cost: with the panel open there is a live ImGuiDialog and the SDK draws ImGui at each frame. So it is only made
// when it is turned on and deleted when it is turned off. Off it costs nothing: the probe only looks at the cvar.

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <type_traits>

#include <imgui.h>
#include <rex/cvar.h>
#include <rex/platform.h>
#include <rex/ui/imgui_dialog.h>

REXCVAR_DECLARE(bool, nfsmw_panel_audio);

#if REX_PLATFORM_SWITCH
extern "C" uint64_t RexSwitchPerfLeer(unsigned id);  // 29/10 (switch_perf.cpp)
#endif

namespace nfsmw::panel_audio {

inline constexpr size_t kHistoria = 180;              // some 24 engine updates a second: ~7.5 s
inline constexpr int64_t kCorteMinimoNs = 100'000'000;  // cuts that count (those that can be heard)
inline constexpr int64_t kCorteLargoNs = 300'000'000;   // those the probe also writes to the log

struct Punto {
  float rpm = 0.0f;
  float delta_media = 0.0f;
  int16_t vol_ac = 0, vol_dc = 0;
  bool apagada = false;
};

// What the engine's probe publishes, of the double engine on show (the one with the highest mean DMX: the player's).
// The probe keeps a Foto an engine and copies the chosen one here, so changing engine does not lose the cuts or the
// history.
struct Foto {
  uint32_t objeto = 0;
  int64_t actualizado_ns = 0;
  uint64_t actualizaciones = 0;
  float rpm = 0.0f, delta = 0.0f, delta_media = 0.0f, peso_a = 0.0f;
  int32_t dmx = 0, g_aems = 0, g_ac = 0, g_dc = 0, vol_ac = 0, vol_dc = 0;
  float dmx_media = 0.0f;  // slow mean of the DMX (about 4 s): decides which engine is shown
  // What decides the Ac gain (sub_821CF770): B = lerp(P, lerp(data124, data144, peso_a), T), T = q / 35. And the AEMS
  // object's parameter (the loop layers in XMA), from -32767 to 0.
  float b = 0.0f, q = 0.0f, datos124 = 0.0f, datos144 = 0.0f;
  int32_t aems_param = 0;
  // Updates with an rpm delta of exactly 0 (the car did not move since the previous one: audio at 30 Hz with fewer
  // FPS), in the last second and since the beginning.
  int64_t ventana_ns = 0;
  uint32_t ceros_ventana = 0, act_ventana = 0;
  float ceros_pct = 0.0f, act_s = 0.0f;
  // And those that repeat the previous rpm and delta (no new capture of the rpm).
  uint32_t repetidos_ventana = 0;
  float repetidos_pct = 0.0f, delta_anterior = 0.0f, rpm_anterior = 0.0f;
  // How much they jump, in 2 s windows: the delta per update (the game's) and the same delta taken to 1/30 s with the
  // real time between updates (what the Xbox 360 would see at 30 FPS if the game moves with real time); also the
  // weight each would give, the Ac volume (mean jump between updates) and the time between updates.
  int64_t anterior_ns = 0, salto_ventana_ns = 0;
  std::array<float, 4> normalizados{};
  uint32_t normalizados_n = 0;
  double s_d = 0, s_d2 = 0, s_n = 0, s_n2 = 0, s_p = 0, s_p2 = 0, s_q = 0, s_q2 = 0, s_t = 0, s_t2 = 0, s_salto = 0;
  uint32_t s_cuenta = 0;
  float sd_delta = 0, sd_norm = 0, sd_peso = 0, sd_peso_norm = 0, sd_dt_ms = 0, dt_ms = 0, salto_ac = 0;
  int32_t vol_ac_anterior = 0;
  uint64_t ceros_total = 0, act_total = 0;
  uint64_t huecos_ac = 0, huecos_dc = 0;  // stretches of over 50 ms without filling a buffer, by synthesiser
  bool apagada = false;
  int64_t apagada_desde_ns = 0;
  float rpm_al_apagar = 0.0f;
  uint32_t cortes = 0, cortes_largos = 0;
  float ultimo_ms = 0.0f, ultimo_rpm_antes = 0.0f, ultimo_rpm_despues = 0.0f;
  int64_t ultimo_ns = 0;
  std::array<Punto, kHistoria> historia{};
  uint32_t n = 0;  // puntos escritos (anillo)
};

// The level each voice adds to the game's mix, measured at the sum with gain (nfsmw_audio_suma.cpp): energy of source
// x gain in half-second windows, by voice (the source of its mixer slot). It shows which voice falls when the engine
// goes flat (the AEMS layer in XMA cannot be measured alone in the SDK: it arrives mixed).
inline constexpr size_t kVocesPanel = 8;
inline constexpr size_t kVentanasVoz = 40;  // 20 s
struct VozMezcla {
  uint32_t origen = 0;
  float db = -120.0f, db_media = -120.0f;  // ultima ventana y media lenta (unos 5 s)
  uint32_t hz = 0;                         // samples a second added (all its outputs)
  std::array<float, kVentanasVoz> historia{};
  uint32_t n = 0;
};

inline std::mutex g_cerrojo;
inline Foto g_foto;
inline std::array<VozMezcla, kVocesPanel> g_voces;  // those with the highest mean level; with g_cerrojo
inline uint32_t g_voces_n = 0;
inline std::atomic<bool> g_abierto{false};  // a dialog exists or was asked for (the app's watchdog looks at it)

// The cvar is a plain bool the menu writes; the watchdog and the engine's thread read this atomic copy, set when the
// watchdog starts (Seguir) and at each change of the cvar.
inline std::atomic<bool> g_encendido{false};
inline bool Activo() { return g_encendido.load(std::memory_order_acquire); }
inline void Seguir() {
  g_encendido.store(REXCVAR_GET(nfsmw_panel_audio), std::memory_order_release);
  // The notice comes with the raw text ("true", "1"...) on the thread that has just written the cvar: it is read
  // already converted.
  rex::cvar::RegisterChangeCallback("nfsmw_panel_audio", [](std::string_view, std::string_view) {
    g_encendido.store(REXCVAR_GET(nfsmw_panel_audio), std::memory_order_release);
  });
}

class DialogoPanel final : public rex::ui::ImGuiDialog {
 public:
  explicit DialogoPanel(rex::ui::ImGuiDrawer* dibujante) : ImGuiDialog(dibujante) {}
  ~DialogoPanel() override { g_abierto.store(false, std::memory_order_release); }

 protected:
  void OnDraw(ImGuiIO& io) override {
    if (!Activo()) {
      Close();  // ImGuiDialog::Draw deletes it on return
      return;
    }
    {
      std::lock_guard<std::mutex> cerrojo(g_cerrojo);
      foto_ = g_foto;
      voces_ = g_voces;
      voces_n_ = g_voces_n;
    }
    MedirAudout(io.DeltaTime);

    const float ancho = std::min(io.DisplaySize.x * 0.42f, 470.0f);
    ImGui::SetNextWindowPos(ImVec2(16.0f, 16.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(ancho, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.72f);
    const ImGuiWindowFlags banderas = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                      ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                                      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize;
    if (ImGui::Begin("##nfsmw_panel_audio", nullptr, banderas)) {
      DibujarMotor();
      ImGui::Separator();
      DibujarVoces();
      ImGui::Separator();
      DibujarAudout();
    }
    ImGui::End();
  }

 private:
  static constexpr ImVec4 kAc{0.40f, 1.00f, 0.40f, 1.0f};   // verde: aceleracion
  static constexpr ImVec4 kDc{1.00f, 0.65f, 0.25f, 1.0f};   // naranja: deceleracion
  static constexpr ImVec4 kRpm{0.35f, 0.75f, 1.00f, 1.0f};  // azul
  static constexpr ImVec4 kRojo{1.00f, 0.35f, 0.35f, 1.0f};

  void DibujarMotor() {
    const Foto& f = foto_;
    if (f.objeto == 0) {
      ImGui::TextDisabled("Engine: no dual engine seen yet");
      return;
    }
    const double ahora = double(AhoraNs());
    ImGui::Text("Engine 0x%08X  DMX %d avg %.0f  (%.0f updates/s)", f.objeto, f.dmx, f.dmx_media,
                ActualizacionesPorSegundo());
    ImGui::TextColored(kRpm, "RPM %5.0f", f.rpm);
    ImGui::SameLine();
    ImGui::Text("  delta %6.1f  avg %6.1f  blend %.2f", f.delta, f.delta_media, f.peso_a);
    ImGui::TextColored(kAc, "Accel (Ac)  vol %3d  gain %5d", f.vol_ac, f.g_ac);
    ImGui::SameLine();
    ImGui::Text("  holes %llu", static_cast<unsigned long long>(f.huecos_ac));
    ImGui::TextColored(kDc, "Decel (Dc)  vol %3d  gain %5d", f.vol_dc, f.g_dc);
    ImGui::SameLine();
    ImGui::Text("  holes %llu  AEMS %d", static_cast<unsigned long long>(f.huecos_dc), f.g_aems);
    // Where the Ac gain comes from. With T = 1, B goes from data124 (weight 0) to data144 (weight 1).
    ImGui::Text("Ac B %.3f (%.3f..%.3f)  q %.1f (T %.2f)  AEMS param %d", f.b, f.datos124, f.datos144, f.q,
                std::clamp(f.q / 35.0f, 0.0f, 1.0f), f.aems_param);
    ImGui::Text("Zero rpm delta: %.0f %%  repeated: %.0f %%  of %.0f upd/s (zero total %.1f %%)", f.ceros_pct,
                f.repetidos_pct, f.act_s, f.act_total ? 100.0 * double(f.ceros_total) / double(f.act_total) : 0.0);
    ImGui::Text("2 s jitter: delta sd %.1f (1/30 s: %.1f)  blend sd %.3f (1/30 s: %.3f)", f.sd_delta, f.sd_norm,
                f.sd_peso, f.sd_peso_norm);
    ImGui::Text("  Ac vol step %.1f/upd   upd dt %.1f ms (sd %.1f)", f.salto_ac, f.dt_ms, f.sd_dt_ms);
    if (f.vol_ac + f.vol_dc < 24) {
      ImGui::TextColored(kRojo, "ENGINE LAYERS QUIET (Ac+Dc vol %d)", f.vol_ac + f.vol_dc);
    }
    if (f.apagada) {
      ImGui::TextColored(kRojo, "ACCEL LAYER OFF  %.0f ms (from %.0f rpm)", (ahora - double(f.apagada_desde_ns)) / 1e6,
                         f.rpm_al_apagar);
    } else {
      ImGui::TextDisabled("Accel layer on");
    }
    ImGui::Text("Cuts >=100 ms: %u  (>=300 ms: %u)", f.cortes, f.cortes_largos);
    if (f.ultimo_ns != 0) {
      ImGui::Text("Last: %.0f ms, rpm %.0f -> %.0f, %.1f s ago", f.ultimo_ms, f.ultimo_rpm_antes,
                  f.ultimo_rpm_despues, (ahora - double(f.ultimo_ns)) / 1e9);
    }

    // RPM (on the scale of what has been seen, at least 8000) and the two volumes (0-127), with the cuts shaded.
    float rpm_max = 8000.0f;
    const uint32_t n = std::min<uint32_t>(f.n, kHistoria);
    for (uint32_t i = 0; i < n; ++i) rpm_max = std::max(rpm_max, f.historia[i].rpm);
    Grafica("RPM", 70.0f, [&](uint32_t i) { return Punto_(i).rpm / rpm_max; }, kRpm, nullptr, nullptr);
    Grafica("Volume Ac (green) / Dc (orange)", 90.0f, [&](uint32_t i) { return Punto_(i).vol_ac / 127.0f; }, kAc,
            [&](uint32_t i) { return Punto_(i).vol_dc / 127.0f; }, &kDc);
  }

  void DibujarAudout() {
#if REX_PLATFORM_SWITCH
    ImGui::Text("audout: missing %.2f %% of frames (%.0f/s)", faltan_pct_, faltan_s_);
    ImGui::Text("clipped samples %.0f/s   mix peak %.2f", saturadas_s_,
                double(RexSwitchPerfLeer(23)) / 10000.0);
#else
    ImGui::TextDisabled("audout counters: Switch only");
#endif
  }

  // The mix's voices with the highest level: the buffer's address, samples a second, dB of the last window and of the
  // mean, and 20 s of history (from -70 to 0 dB) with the falls of 6 dB or more below their mean in red.
  void DibujarVoces() {
    if (voces_n_ == 0) {
      ImGui::TextDisabled("Mixer voices: none measured yet");
      return;
    }
    ImGui::TextUnformatted("Mixer voices (level into the game mix, dB)");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (uint32_t k = 0; k < voces_n_; ++k) {
      const VozMezcla& v = voces_[k];
      const bool caida = v.db < v.db_media - 6.0f;
      const ImVec4 color = caida ? kRojo : ImVec4(0.85f, 0.85f, 0.85f, 1.0f);
      ImGui::TextColored(color, "%08X %6u Hz %6.1f (avg %6.1f)", v.origen, v.hz, v.db, v.db_media);
      ImGui::SameLine();
      const ImVec2 p0 = ImGui::GetCursorScreenPos();
      const float alto = ImGui::GetTextLineHeight();
      const ImVec2 tam(std::max(ImGui::GetContentRegionAvail().x, 40.0f), alto);
      dl->AddRectFilled(p0, ImVec2(p0.x + tam.x, p0.y + tam.y), IM_COL32(20, 20, 24, 220));
      const uint32_t n = std::min<uint32_t>(v.n, kVentanasVoz);
      auto x = [&](uint32_t i) { return p0.x + tam.x * float(i + (kVentanasVoz - n)) / float(kVentanasVoz - 1); };
      auto y = [&](float db) { return p0.y + tam.y - std::clamp((db + 70.0f) / 70.0f, 0.0f, 1.0f) * tam.y; };
      auto h = [&](uint32_t i) { return v.historia[(v.n - n + i) % kVentanasVoz]; };
      for (uint32_t i = 1; i < n; ++i) {
        const bool baja = h(i) < v.db_media - 6.0f;
        dl->AddLine(ImVec2(x(i - 1), y(h(i - 1))), ImVec2(x(i), y(h(i))),
                    baja ? IM_COL32(255, 90, 90, 255) : IM_COL32(120, 200, 255, 255), 1.5f);
      }
      ImGui::Dummy(tam);
    }
  }

  // Once a second: frames missing when the audout buffers were filled and saturated samples since the last one.
  void MedirAudout(float dt) {
#if REX_PLATFORM_SWITCH
    if (dt > 0.0f) edad_ += dt;
    if (edad_ < 1.0f && primera_ == false) return;
    const uint64_t mezcladas = RexSwitchPerfLeer(24), faltan = RexSwitchPerfLeer(25), saturadas = RexSwitchPerfLeer(21);
    if (primera_ == false && edad_ > 0.0f) {
      const double dm = double(mezcladas - mezcladas_antes_), df = double(faltan - faltan_antes_);
      faltan_pct_ = dm + df > 0.0 ? 100.0 * df / (dm + df) : 0.0;
      faltan_s_ = df / edad_;
      saturadas_s_ = double(saturadas - saturadas_antes_) / edad_;
    }
    primera_ = false;
    edad_ = 0.0f;
    mezcladas_antes_ = mezcladas;
    faltan_antes_ = faltan;
    saturadas_antes_ = saturadas;
#else
    (void)dt;
#endif
  }

  const Punto& Punto_(uint32_t i) const {
    // i = 0 the oldest of those there are
    const uint32_t n = std::min<uint32_t>(foto_.n, kHistoria);
    return foto_.historia[(foto_.n - n + i) % kHistoria];
  }

  double ActualizacionesPorSegundo() {
    const int64_t ahora = AhoraNs();
    if (ritmo_desde_ns_ == 0 || foto_.objeto != ritmo_objeto_) {
      ritmo_desde_ns_ = ahora;
      ritmo_cuenta_ = foto_.actualizaciones;
      ritmo_objeto_ = foto_.objeto;
    } else if (ahora - ritmo_desde_ns_ >= 1'000'000'000) {
      ritmo_ = double(foto_.actualizaciones - ritmo_cuenta_) * 1e9 / double(ahora - ritmo_desde_ns_);
      ritmo_desde_ns_ = ahora;
      ritmo_cuenta_ = foto_.actualizaciones;
    }
    return ritmo_;
  }

  template <typename F, typename G>
  void Grafica(const char* titulo, float alto, F valor, const ImVec4& color, G segundo, const ImVec4* color2) {
    ImGui::TextUnformatted(titulo);
    const ImVec2 tam(ImGui::GetContentRegionAvail().x, alto);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + tam.x, p0.y + tam.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, IM_COL32(20, 20, 24, 220));
    const uint32_t n = std::min<uint32_t>(foto_.n, kHistoria);
    auto x = [&](uint32_t i) { return p0.x + tam.x * float(i + (kHistoria - n)) / float(kHistoria - 1); };
    auto y = [&](float v) { return p1.y - std::clamp(v, 0.0f, 1.0f) * tam.y; };
    for (uint32_t i = 0; i < n; ++i) {  // cuts shaded in red
      if (Punto_(i).apagada) {
        dl->AddRectFilled(ImVec2(x(i), p0.y), ImVec2(x(i) + tam.x / float(kHistoria - 1) + 1.0f, p1.y),
                          IM_COL32(160, 30, 30, 110));
      }
    }
    const ImU32 c1 = ImGui::ColorConvertFloat4ToU32(color);
    for (uint32_t i = 1; i < n; ++i) dl->AddLine(ImVec2(x(i - 1), y(valor(i - 1))), ImVec2(x(i), y(valor(i))), c1, 1.5f);
    if constexpr (!std::is_same_v<G, std::nullptr_t>) {
      const ImU32 c2 = ImGui::ColorConvertFloat4ToU32(*color2);
      for (uint32_t i = 1; i < n; ++i)
        dl->AddLine(ImVec2(x(i - 1), y(segundo(i - 1))), ImVec2(x(i), y(segundo(i))), c2, 1.5f);
    }
    ImGui::Dummy(tam);
  }

  static int64_t AhoraNs() {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
  }

  Foto foto_{};
  std::array<VozMezcla, kVocesPanel> voces_{};
  uint32_t voces_n_ = 0;
  float edad_ = 0.0f;
  bool primera_ = true;
  uint64_t mezcladas_antes_ = 0, faltan_antes_ = 0, saturadas_antes_ = 0;
  double faltan_pct_ = 0.0, faltan_s_ = 0.0, saturadas_s_ = 0.0;
  int64_t ritmo_desde_ns_ = 0;
  uint64_t ritmo_cuenta_ = 0;
  uint32_t ritmo_objeto_ = 0;
  double ritmo_ = 0.0;
};

}  // namespace nfsmw::panel_audio
