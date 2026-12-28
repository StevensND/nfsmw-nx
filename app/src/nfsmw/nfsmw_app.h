// nfsmw - ReXGlue Recompiled Project
//
// Customize your app by overriding virtual hooks from rex::ReXApp.

#pragma once

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/rex_app.h>
#include <rex/ui/overlay/debug_overlay.h>
#include <rex/system/kernel_state.h>  // HANG WATCHDOG
#include <rex/system/xthread.h>       // HANG WATCHDOG

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <optional>
#include <map>  // HANG WATCHDOG - the signature is sorted by thread id
#include <string>
#include <thread>
#include <vector>

#if defined(NFSMW_NATIVE_SHADER_LIBRARY)
#include "nfsmw_shader_hooks.h"
#endif

namespace nfsmw::ediciones {
void Registrar();  // nfsmw_ediciones.cpp
}
#include "nfsmw_ajustes_graficos.h"
#include "nfsmw_menu_ajustes.h"
#if defined(NFSMW_MOTOR_BASE)
#include "nfsmw_actualizacion.h"
#include "nfsmw_vincular_mega.h"
#include "../game_menu.h"  // the base's menu
#include "nfsmw_menu_base.h"
#endif
#include "nfsmw_panel_perfil.h"
#include "nfsmw_copias_partidas.h"
#include "nfsmw_trucos.h"
#include "nfsmw_dos_jugadores.h"
#include "nfsmw_deko3d_d3d_app.h"  // 19/10: renderizador deko3d a nivel de Direct3D
#include "nfsmw_entorno_mesa.h"
#include "nfsmw_nativo_captura.h"
#include "nfsmw_nativo_sistema.h"
#include "nfsmw_perfil_pc.h"
#include "nfsmw_progreso_shaders.h"
#include "nfsmw_panel_audio.h"  // 29/10
#include "../banjo_pgo.h"  // nfsmw-nx (2026-12-03, rebase): the base's PGO profile collection
#include "nfsmw_prueba_entrada.h"
#if NFSMW_DEKO3D
#include "nfsmw_dk_presentador.h"  // 12/10: PantallaDeInicio
#endif
#include "nfsmw_video_nativo.h"  // HANG WATCHDOG - cutscene frames with FFmpeg
// The frames of the last finished second (banjo_renut_tuning.cpp).
namespace nfsmw::contador {
uint32_t FotogramasUltimoSegundo();
}  // namespace nfsmw::contador

namespace banjo::renut_gpu {
uint64_t FotogramasJuego();  // nfsmw-nx (2026-12-03, rebase): nfsmw_render/src/gpu/banjo_renut_tuning.cpp
}

class NfsmwApp : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;

  static std::unique_ptr<rex::ui::WindowedApp> Create(
      rex::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<NfsmwApp>(new NfsmwApp(ctx, "nfsmw",
        PPCImageConfig));
  }

  // ==========================================================================
  //  0. NATIVE RENDERER
  //
  //  With nfsmw_renderizador = "nativo" the graphics system is the app's own
  //  (nfsmw_nativo_sistema.cpp) and the emulation plugin is not loaded:
  //  ReXApp::SetupPresentation only loads it if config.graphics is empty.
  //  The code default is still emulation. See docs/native-renderer.md.
  // ==========================================================================
  void OnPreSetup(rex::RuntimeConfig& config) override {
#if NFSMW_DEKO3D
    // The start screen, the notice (nfsmw_dk_logo_inicio.cpp), first of all: before the SDK makes the window, the
    // presenter and the game.
    nfsmw::deko::PantallaDeInicio();
#endif
    if (nfsmw::nativo::Activo()) {
      config.graphics = nfsmw::nativo::CrearSistemaGrafico();
    }
    // Automated tests: virtual gamepad if nfsmw_prueba_botones has a script.
    nfsmw::prueba::EnvolverEntrada(config);
  }

  // Available hooks, unused:
  //   void OnLoadXexImage(std::string& xex_image) override {}
  //   void OnPostLoadXexImage() override {}
  //   void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {}
  //   void OnShutdown() override {}
  //
  // The three below are used: portable paths, mandatory settings
  // and the fps counter.
  std::unique_ptr<rex::ui::ImmediateDrawer> OnCreateImmediateDrawer() override {
    if (nfsmw::deko3d_d3d::Activo()) {
      return nfsmw::deko3d_d3d::CrearDrawer();
    }
    return rex::ReXApp::OnCreateImmediateDrawer();
  }

  std::optional<rex::PathConfig> OnFinalizePaths(const rex::PathConfig& defaults,
                                                 std::function<void(rex::PathConfig)> resume) override {
    if (nfsmw::deko3d_d3d::Activo() && !nfsmw::deko3d_d3d::Arrancar(app_context(), [this] { return imgui_drawer(); })) {
      REXLOG_ERROR("[deko3d_d3d] No se pudo crear el dispositivo grafico del renderizador");
    }
    return rex::ReXApp::OnFinalizePaths(defaults, std::move(resume));
  }

  void OnWindowPixelSizeChanged(uint32_t pixel_width, uint32_t pixel_height) override {
    rex::ReXApp::OnWindowPixelSizeChanged(pixel_width, pixel_height);
    if (nfsmw::deko3d_d3d::Activo()) {
      nfsmw::deko3d_d3d::Redimensionar();
    }
  }

  // One NRO for every edition (nfsmw_ediciones.cpp, docs/editions.md): the SDK's converter, registered before
  // default.xex is loaded, moves another edition's into the layout of the Spanish PAL one.
  void OnLoadXexImage(std::string& xex_image) override {
    nfsmw::ediciones::Registrar();
    nfsmw::dos_jugadores::Registrar();  // split screen: one player per controller (issue 37)
    rex::ReXApp::OnLoadXexImage(xex_image);
  }

  // Hooks available and not used:
  //   void OnPostLoadXexImage() override {}
  //   void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {}
  //   void OnShutdown() override {}
  //
  // The three below ARE used: portable paths, required settings and the FPS counter.

 protected:
  // ==========================================================================
  //  1. PORTABLE PATHS: find the ISO next to the .exe
  //
  //  Without this, starting without --game_data_root dies with
  //      "--game_data_root was not provided."
  //  because SetupEnvironment only looks at the cvar and, if it is empty,
  //  ConstructRuntime aborts.
  //
  //  OnConfigurePaths is called right after the PathConfig is built and
  //  before anyone uses it, so it is the place to fill the gap.
  //
  //  ORDER MATTERS: this runs before nfsmw.toml is loaded (the SDK
  //  reads it a few lines further down, in SetupEnvironment). So the actual
  //  priority is: --game_data_root from the command line, and otherwise
  //  whatever is found right here. Setting game_data_root in the toml does
  //  not work, and that is not our doing: it is how the SDK is ordered.
  //
  //  It searches, in this order:
  //    1. an .iso whose name matches the executable's
  //    2. any other .iso in the folder, in alphabetical order
  //    3. a game_root\ folder, in case someone prefers to extract it
  //
  //  (1) exists so that a folder with NFS_Most_Wanted.exe and
  //  NFS_Most_Wanted.iso works unambiguously even if there are more images.
  // ==========================================================================
  // ==========================================================================
  //  COPY OF THE SAVES, NEXT TO THE EXECUTABLE
  //
  //  The game's saves live where the runtime puts them, which is an opaque
  //  place: <data>/<xuid>/<title>/<type>/<name>. The player cannot see them and
  //  there is no convenient way to copy them or recover a corrupted one.
  //
  //  With content_backup_root, the runtime also leaves a copy sorted by
  //  profile when each save is closed:
  //      saves/<profile>/actual      the latest save
  //      saves/<profile>/anterior    the previous one, in case the latest gets corrupted
  //
  //  On the Switch the NRO is in sdmc:/switch/nfsmw/, so this gives
  //  sdmc:/switch/nfsmw/saves. On PC, next to the .exe, like everything else.
  //
  //  ORDER: this runs before nfsmw.toml is read, so the toml can
  //  change the folder or leave it empty to copy nothing.
  // ==========================================================================
  std::vector<std::string> avisos_partidas_;

  void ElegirCarpetaDePartidas(rex::PathConfig& paths) {
    const auto carpeta = rex::filesystem::GetExecutableFolder();
    if (carpeta.empty()) {
      return;
    }
    const auto saves = carpeta / "saves";
    // What the user passes on the command line wins (and then the usual structure stays).
    if (!rex::cvar::GetFlagByName("user_data_root").empty()) {
      avisos_partidas_.push_back("user_data_root indicado a mano: las partidas siguen con la estructura de siempre");
      return;
    }
    // Without the SDK's option (or if it cannot be set) nothing is migrated: that SDK would look for the saves where
    // they no longer are.
    if (rex::cvar::GetFlagInfo("content_carpeta_por_nombre") == nullptr ||
        !rex::cvar::SetFlagByName("content_carpeta_por_nombre", "true")) {
      avisos_partidas_.push_back("SDK sin content_carpeta_por_nombre: las partidas siguen en " +
                                 rex::path_to_utf8(carpeta / "nfsmw") + " con la estructura de siempre");
      return;
    }
    paths.user_data_root = saves;
    // The caches go beside the NRO, in <NRO folder>/cache (not in saves).
    if (rex::cvar::GetFlagByName("cache_root").empty()) {
      paths.cache_root = carpeta / "cache";
    }
    MoverPartidas(carpeta / "nfsmw", saves);
    // What earlier versions left in saves/cache (and the SDK's cache that step 3 brings from nfsmw/cache) goes back
    // beside the NRO.
    MoverCacheNativa(saves / "cache", carpeta / "cache");
    // Manual copies of the menu's Saves tab: a requested restore is applied here, before the game reads the saves.
    nfsmw::copias::AplicarRestauracionPendiente(saves, avisos_partidas_);
    nfsmw::copias::RegistrarApartadoSave(saves);
  }

  // All with error_code and no exceptions; nothing is deleted after any read error. Lists a folder's entries. false
  // on any error (and then nothing may be decided from the list).
  static bool ListarCarpeta(const std::filesystem::path& carpeta, std::vector<std::filesystem::directory_entry>& salida) {
    namespace fs = std::filesystem;
    salida.clear();
    std::error_code ec;
    fs::directory_iterator it(carpeta, ec);
    if (ec) return false;
    for (; it != fs::directory_iterator(); it.increment(ec)) {
      if (ec) return false;
      salida.push_back(*it);
    }
    return !ec;
  }

  static bool EsDirectorio(const std::filesystem::directory_entry& e) {
    std::error_code ec;
    return e.is_directory(ec) && !ec;
  }

  static bool EsXuid(const std::filesystem::path& nombre) {
    const auto n = nombre.string();
    return n.size() == 16 && n.find_first_not_of("0123456789ABCDEFabcdef") == std::string::npos;
  }

  // A save is valid if it has at least one file with data (a 0-byte save does not count).
  static bool PartidaConDatos(const std::filesystem::path& carpeta) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::recursive_directory_iterator it(carpeta, ec);
    if (ec) return false;
    for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (ec) return false;
      std::error_code e;
      if (it->is_regular_file(e) && !e && it->file_size(e) > 0 && !e) return true;
    }
    return false;
  }

  // It could be walked whole without a single error and all its files are 0 bytes.
  static bool PartidaVaciaComprobada(const std::filesystem::path& carpeta) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::recursive_directory_iterator it(carpeta, ec);
    if (ec) return false;
    for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (ec) return false;
      std::error_code e;
      const bool fichero = it->is_regular_file(e);
      if (e) return false;
      if (fichero) {
        const auto bytes = it->file_size(e);
        if (e || bytes != 0) return false;
      } else if (!it->is_directory(e) || e) {
        return false;  // neither a file nor a folder: better left alone
      }
    }
    return !ec;
  }

  // Removes the empty folders from the bottom up. fs::remove only deletes a folder that is empty: never data.
  static void QuitarCarpetasVacias(const std::filesystem::path& carpeta) {
    std::vector<std::filesystem::directory_entry> entradas;
    if (!ListarCarpeta(carpeta, entradas)) return;
    for (const auto& e : entradas) {
      if (EsDirectorio(e)) QuitarCarpetasVacias(e.path());
    }
    std::error_code ec;
    std::filesystem::remove(carpeta, ec);  // fails and does nothing if something is left in it
  }

  bool Renombrar(const std::filesystem::path& de, const std::filesystem::path& a) {
    std::error_code e;
    if (std::filesystem::exists(a, e) || e) {
      avisos_partidas_.push_back("no se mueve " + rex::path_to_utf8(de) + ": ya existe " + rex::path_to_utf8(a));
      return false;
    }
    std::filesystem::create_directories(a.parent_path(), e);
    e.clear();
    std::filesystem::rename(de, a, e);
    avisos_partidas_.push_back((e ? "NO se pudo mover " : "movido ") + rex::path_to_utf8(de) + " -> " +
                               rex::path_to_utf8(a) + (e ? " (" + e.message() + ")" : ""));
    return !e;
  }

  // Moves each file of a tree to the same relative path under the destination, never over anything that exists.
  /*
   * std::filesystem::remove_all fails on the Switch (it deletes while it walks the folder, which does not work on
   * Horizon). Here it is listed whole first and then deleted: each folder after its contents. Returns the first
   * error.
   */
  static std::error_code BorrarArbol(const std::filesystem::path& ruta) {
    namespace fs = std::filesystem;
    std::error_code e;
    const auto estado = fs::symlink_status(ruta, e);
    if (e) return e.value() == int(std::errc::no_such_file_or_directory) ? std::error_code() : e;
    if (fs::is_directory(estado)) {
      std::vector<fs::directory_entry> entradas;
      if (!ListarCarpeta(ruta, entradas)) return std::make_error_code(std::errc::io_error);
      for (const auto& entrada : entradas) {
        if (const auto e2 = BorrarArbol(entrada.path())) return e2;
      }
    }
    fs::remove(ruta, e);
    return e;
  }

  void MoverArbol(const std::filesystem::path& origen, const std::filesystem::path& destino) {
    std::vector<std::filesystem::directory_entry> entradas;
    if (!ListarCarpeta(origen, entradas)) {
      avisos_partidas_.push_back("no se pudo leer " + rex::path_to_utf8(origen) + ": se deja como esta");
      return;
    }
    for (const auto& e : entradas) {
      if (EsDirectorio(e)) {
        std::error_code ec;
        if (!std::filesystem::exists(destino / e.path().filename(), ec) && !ec) {
          Renombrar(e.path(), destino / e.path().filename());  // the whole folder at once
        } else {
          MoverArbol(e.path(), destino / e.path().filename());  // merge file by file
        }
      } else {
        Renombrar(e.path(), destino / e.path().filename());
      }
    }
  }

  // The first time: what is in <folder>/nfsmw goes to <folder>/saves, and the old backup goes. It only renames (same
  // card). The only things it deletes: old copies of a profile whose new save could be read whole, saves read whole
  // with every file at 0 bytes, and empty folders. If it is cut half way the next start finishes it: the copies put
  // aside (<folder>.copia_antigua) are always taken up again (step 4).
  void MoverPartidas(const std::filesystem::path& vieja, const std::filesystem::path& saves) {
    namespace fs = std::filesystem;
    using Entradas = std::vector<fs::directory_entry>;
    std::error_code ec;
    ruta_traslado_ = saves / "traslado.txt";
    // 0. A cut between moving a container and its header. Until that note is resolved nothing else is moved (there is
    // one note only, and another move would need it).
    if (!TerminarTrasladoCortado()) {
      avisos_partidas_.push_back("hay un traslado anterior sin terminar (" + rex::path_to_utf8(ruta_traslado_) +
                                 "): no se traslada nada mas hasta resolverlo; se reintenta al arrancar");
      return;
    }
    if (fs::is_directory(vieja, ec)) {
      fs::create_directories(saves, ec);  // for the move's note
      Entradas xuids, titulos, tipos, partidas;
      if (ListarCarpeta(vieja, xuids)) {
        for (const auto& xuid : xuids) {
          if (!EsXuid(xuid.path().filename()) || !EsDirectorio(xuid) || !ListarCarpeta(xuid.path(), titulos)) continue;
          for (const auto& titulo : titulos) {
            if (!EsDirectorio(titulo) || !ListarCarpeta(titulo.path(), tipos)) continue;
            for (const auto& tipo : tipos) {
              const auto ntipo = tipo.path().filename();
              if (ntipo == "Headers" || !EsDirectorio(tipo) || !ListarCarpeta(tipo.path(), partidas)) continue;
              for (const auto& partida : partidas) {
                if (!EsDirectorio(partida)) continue;
                const auto nombre = partida.path().filename().string();
                const auto cab = titulo.path() / "Headers" / ntipo / (nombre + ".header");
                if (ntipo == "00000002") {
                  // 2. Store content: to the SAME path in saves (where the SDK looks for it), as a set.
                  MoverConjunto(partida.path(), cab, saves / partida.path().lexically_relative(vieja),
                                saves / cab.lexically_relative(vieja));
                } else {
                  // 1. Each save with its header: -> saves/<folder> and saves/<folder>/<name>.header.
                  MoverUnaPartida(partida.path(), cab, saves);
                }
              }
            }
            // A header without its container that does not come from a noted move (TerminarTrasladoCortado) is joined
            // to nothing: whose it is cannot be known. It stays in nfsmw and is reported.
            Entradas cabtipos, cabs;
            if (!ListarCarpeta(titulo.path() / "Headers", cabtipos)) continue;
            for (const auto& ct : cabtipos) {
              if (!EsDirectorio(ct) || !ListarCarpeta(ct.path(), cabs)) continue;
              for (const auto& c : cabs) {
                const auto fichero = c.path().filename().string();
                if (fichero.size() <= 7 || fichero.substr(fichero.size() - 7) != ".header") continue;
                std::error_code e1;
                if (fs::exists(titulo.path() / ct.path().filename() / fichero.substr(0, fichero.size() - 7), e1) || e1)
                  continue;
                avisos_partidas_.push_back("se deja la cabecera " + rex::path_to_utf8(c.path()) +
                                           ": su partida no esta y no se sabe de quien es");
              }
            }
          }
        }
      }
      // 3. The rest of the first level (achievements, profile settings...) to the same path inside saves, never over
      // anything. The xuid folders (with what could not be moved) stay in nfsmw, whether they can be read or not.
      Entradas primero;
      if (ListarCarpeta(vieja, primero)) {
        for (const auto& e : primero) {
          if (EsXuid(e.path().filename())) continue;
          std::error_code e1;
          const bool dir = e.is_directory(e1);
          if (e1) continue;
          // The SDK's cache (nfsmw/cache) goes straight beside the NRO, with duplicates resolved as cache; it never
          // goes through saves.
          if (dir && Minusculas(e.path().filename().string()) == "cache") {
            MoverCacheNativa(e.path(), vieja.parent_path() / "cache");
            continue;
          }
          if (dir) {
            MoverArbol(e.path(), saves / e.path().filename());
          } else {
            Renombrar(e.path(), saves / e.path().filename());
          }
        }
      }
      QuitarCarpetasVacias(vieja);
      if (fs::exists(vieja, ec)) {
        avisos_partidas_.push_back("la carpeta antigua " + rex::path_to_utf8(vieja) +
                                   " no ha quedado vacia: lo que queda no se ha podido mover (ver arriba)");
      } else {
        avisos_partidas_.push_back("quitada la carpeta antigua " + rex::path_to_utf8(vieja));
      }
    }
    //4. Old copies (actual/anterior). First, each profile that only has the copy is put aside as
    //   <folder>.copia_antigua; then each one put aside (now or at a start that was cut) is resolved:
    //   - if the save is not in its place, it is recovered from the largest copy that can be read whole;
    //   - the one put aside is removed only with the save in its place read whole, no remaining copy larger or
    //     unreadable, and no header of its own pending in nfsmw. Otherwise it is kept.
    Entradas perfiles;
    if (!ListarCarpeta(saves, perfiles)) return;
    for (const auto& perfil : perfiles) {
      if (!EsDirectorio(perfil)) continue;
      // The common folders are not profiles, but the old copy of a profile with a reserved name (CACHE) was in
      // saves/CACHE/actual, which on the SD card is the same folder as the common cache. Its actual/anterior (those
      // holding a file with the folder's name) are put aside in perfil_CACHE.copia_antigua, where the rest of step 4
      // looks for it.
      const auto comun = Minusculas(perfil.path().filename().string());
      if (comun == "achievements" || comun == "cache" || comun == "backups") {
        ApartarCopiaReservada(perfil.path(), saves);
        continue;
      }
      if (EsApartada(perfil.path().filename().string()) || !SoloCopiaAntigua(perfil.path())) continue;
      std::error_code e0;
      if (!fs::exists(ApartadaDe(perfil.path()), e0) && !e0) Renombrar(perfil.path(), ApartadaDe(perfil.path()));
    }
    if (!ListarCarpeta(saves, perfiles)) return;
    for (const auto& apartada : perfiles) {
      const auto nombre_ap = apartada.path().filename().string();
      if (!EsDirectorio(apartada) || !EsApartada(nombre_ap) || !SoloCopiaAntigua(apartada.path())) continue;
      // The save and its folder now (CACHE.copia_antigua or perfil_CACHE.copia_antigua -> saves/perfil_CACHE).
      const auto nombre = NombreDeCarpeta(nombre_ap.substr(0, nombre_ap.size() - kSufijoApartada.size()));
      const auto dest = saves / CarpetaDeGuardado(nombre);
      std::error_code e1;
      const bool hay_dest = fs::exists(dest, e1);
      if (e1) continue;
      if (!hay_dest) {
        // Of the two copies, the largest that can be read whole ("actual" when they are the same size). A save of
        // this game is always the same size (62,688 bytes), so a smaller copy is cut.
        const auto bytes_act = BytesSiLeible(apartada.path() / "actual", nombre);
        const auto bytes_ant = BytesSiLeible(apartada.path() / "anterior", nombre);
        const char* copia = nullptr;
        if (bytes_act && (!bytes_ant || *bytes_act >= *bytes_ant)) {
          copia = "actual";
        } else if (bytes_ant) {
          copia = "anterior";
        }
        if (!copia) {
          avisos_partidas_.push_back("se conserva " + rex::path_to_utf8(apartada.path()) +
                                     ": ninguna de sus copias se puede leer entera");
          continue;
        }
        if (!Renombrar(apartada.path() / copia, dest)) continue;
        avisos_partidas_.push_back("recuperada de la copia «" + std::string(copia) + "» la partida " +
                                   rex::path_to_utf8(dest));
      }
      // The one put aside is removed only if the save in its place reads whole, no remaining copy is larger (or
      // unreadable: when in doubt it is kept) and no header of its own is left in the old folder.
      const auto bytes_dest = BytesSiLeible(dest, nombre);
      bool copia_mejor = false;
      for (const char* copia : {"actual", "anterior"}) {
        std::error_code e2;
        const auto fichero = apartada.path() / copia / nombre;
        const bool hay = fs::exists(fichero, e2);
        if (e2) {
          copia_mejor = true;
          continue;
        }
        if (!hay) continue;
        std::error_code e3;
        if (std::filesystem::is_regular_file(fichero, e3) && !e3 && fs::file_size(fichero, e3) == 0 && !e3) continue;
        const auto bytes = BytesSiLeible(apartada.path() / copia, nombre);
        if (!bytes || !bytes_dest || *bytes > *bytes_dest) copia_mejor = true;
      }
      if (!bytes_dest || copia_mejor || CabeceraPendiente(vieja, nombre)) {
        avisos_partidas_.push_back("se conserva la copia antigua " + rex::path_to_utf8(apartada.path()) +
                                   ": no se puede asegurar que el guardado de " + rex::path_to_utf8(dest) +
                                   " sea igual de bueno");
        continue;
      }
      const std::error_code e = BorrarArbol(apartada.path());
      avisos_partidas_.push_back((e ? "NO se pudo quitar la copia antigua " : "quitada la copia antigua ") +
                                 rex::path_to_utf8(apartada.path()) + (e ? " (" + e.message() + ")" : ""));
    }
  }

  // The SDK's own rule (content_manager.cpp, CarpetaDeGuardado): a save named like a common folder (achievements,
  // cache, backups) or ending in .copia_antigua goes to "perfil_<name>", whatever the case.
  static constexpr std::string_view kSufijoApartada = ".copia_antigua";
  static std::string Minusculas(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
  }
  static bool EsApartada(const std::string& nombre) {
    const auto m = Minusculas(nombre);
    return m.size() > kSufijoApartada.size() &&
           m.compare(m.size() - kSufijoApartada.size(), kSufijoApartada.size(), kSufijoApartada) == 0;
  }
  static std::string CarpetaDeGuardado(const std::string& nombre) {
    const auto m = Minusculas(nombre);
    const bool reservado = m == "achievements" || m == "cache" || m == "backups" ||
                           (m.size() >= kSufijoApartada.size() &&
                            m.compare(m.size() - kSufijoApartada.size(), kSufijoApartada.size(), kSufijoApartada) == 0);
    return reservado ? "perfil_" + nombre : nombre;
  }
  static std::string NombreDeCarpeta(const std::string& carpeta) {
    constexpr std::string_view kPrefijo = "perfil_";
    if (carpeta.size() > kPrefijo.size() && carpeta.compare(0, kPrefijo.size(), kPrefijo) == 0) {
      const auto nombre = carpeta.substr(kPrefijo.size());
      if (CarpetaDeGuardado(nombre) == carpeta) return nombre;
    }
    return carpeta;
  }

  // Reads <folder>/<name> whole. Returns its bytes if all of it could be read without an error and it is not empty.
  static std::optional<uint64_t> BytesSiLeible(const std::filesystem::path& carpeta, const std::string& nombre) {
    std::error_code e;
    const auto ruta = carpeta / nombre;
    if (!std::filesystem::is_regular_file(ruta, e) || e) return std::nullopt;
    const auto bytes = std::filesystem::file_size(ruta, e);
    if (e || bytes == 0) return std::nullopt;
    FILE* f = std::fopen(rex::path_to_utf8(ruta).c_str(), "rb");
    if (!f) return std::nullopt;
    std::vector<char> bufer(64 * 1024);
    uint64_t leidos = 0;
    for (;;) {
      const size_t n = std::fread(bufer.data(), 1, bufer.size(), f);
      leidos += n;
      if (n < bufer.size()) break;
    }
    const bool error = std::ferror(f) != 0;
    std::fclose(f);
    if (error || leidos != bytes) return std::nullopt;
    return bytes;
  }
  static bool GuardadoLeible(const std::filesystem::path& carpeta, const std::string& nombre) {
    return BytesSiLeible(carpeta, nombre).has_value();
  }

  // The old folder still has a header of that save (nfsmw/<xuid>/<title>/Headers/<type>/<name>.header) that has not
  // reached its place. On any read error the answer is yes (and the old copy is kept).
  static bool CabeceraPendiente(const std::filesystem::path& vieja, const std::string& nombre) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const bool existe = fs::exists(vieja, ec);
    if (ec) return true;
    if (!existe) return false;
    std::vector<fs::directory_entry> xuids, titulos, tipos;
    if (!ListarCarpeta(vieja, xuids)) return true;
    for (const auto& x : xuids) {
      if (!EsXuid(x.path().filename())) continue;
      std::error_code e;
      if (!x.is_directory(e)) {
        if (e) return true;
        continue;
      }
      if (!ListarCarpeta(x.path(), titulos)) return true;
      for (const auto& t : titulos) {
        const auto cabs = t.path() / "Headers";
        const bool hay = fs::is_directory(cabs, e);
        if (e) return true;
        if (!hay) continue;
        if (!ListarCarpeta(cabs, tipos)) return true;
        for (const auto& tp : tipos) {
          if (fs::exists(tp.path() / (nombre + ".header"), e) || e) return true;
        }
      }
    }
    return false;
  }

  // A folder that only has the old backup (actual and/or anterior, nothing else).
  static bool SoloCopiaAntigua(const std::filesystem::path& carpeta) {
    std::vector<std::filesystem::directory_entry> entradas;
    if (!ListarCarpeta(carpeta, entradas) || entradas.empty()) return false;
    for (const auto& e : entradas) {
      const auto n = e.path().filename();
      if (!EsDirectorio(e) || (n != "actual" && n != "anterior")) return false;
    }
    return true;
  }

  // saves/cache (or achievements, backups) with the actual/ or anterior/ of the old copy of a profile of the same
  // name: each is put aside in saves/perfil_<name>.copia_antigua/<copy>. It only counts if the save is inside (a file
  // with the folder's name, whatever the case); the rest of the common folder is not touched.
  void ApartarCopiaReservada(const std::filesystem::path& comun, const std::filesystem::path& saves) {
    namespace fs = std::filesystem;
    const auto nombre_comun = Minusculas(comun.filename().string());
    for (const char* copia : {"actual", "anterior"}) {
      const auto sub = comun / copia;
      std::error_code e;
      if (!fs::is_directory(sub, e) || e) continue;
      std::vector<fs::directory_entry> dentro;
      if (!ListarCarpeta(sub, dentro)) continue;
      std::string nombre;
      for (const auto& d : dentro) {
        std::error_code e2;
        if (d.is_regular_file(e2) && !e2 && Minusculas(d.path().filename().string()) == nombre_comun) {
          nombre = d.path().filename().string();
        }
      }
      if (nombre.empty()) continue;
      Renombrar(sub, saves / (CarpetaDeGuardado(nombre) + std::string(kSufijoApartada)) / copia);
    }
  }

  static std::filesystem::path ApartadaDe(const std::filesystem::path& carpeta) {
    return carpeta.parent_path() / (carpeta.filename().string() + std::string(kSufijoApartada));
  }

  // Container and header as a set: if either destination exists, or it is not known, nothing is moved; if the header
  // fails, the container goes back. true when it was moved whole.
  bool MoverConjunto(const std::filesystem::path& cont, const std::filesystem::path& cab,
                     const std::filesystem::path& dest, const std::filesystem::path& dest_cab) {
    namespace fs = std::filesystem;
    std::error_code e1, e2, e3;
    const bool hay_cab = fs::exists(cab, e1);
    const bool ocupado_cont = fs::exists(dest, e2);
    const bool ocupado_cab = fs::exists(dest_cab, e3);
    if (e1 || e2 || e3 || ocupado_cont || ocupado_cab) {
      avisos_partidas_.push_back("no se mueve " + rex::path_to_utf8(cont) +
                                 ((ocupado_cont || ocupado_cab) ? ": ya existe su destino; se dejan los dos"
                                                                : ": no se pudo consultar"));
      return false;
    }
    // Before a container and its header are separated the pair is noted in saves/traslado.txt. If it is cut between
    // the two renames, the next start (TerminarTrasladoCortado) joins that header, and only that one.
    if (hay_cab && !EscribirTraslado(cab, dest, dest_cab)) {
      avisos_partidas_.push_back("no se mueve " + rex::path_to_utf8(cont) + ": no se pudo anotar el traslado");
      return false;
    }
    if (!Renombrar(cont, dest)) {
      QuitarTraslado();
      return false;
    }
    if (hay_cab && !Renombrar(cab, dest_cab)) {
      std::error_code e;
      fs::rename(dest, cont, e);
      avisos_partidas_.push_back((e ? "NO se pudo devolver " : "devuelto a su sitio ") + rex::path_to_utf8(cont));
      if (!e) QuitarTraslado();
      return false;
    }
    if (hay_cab) QuitarTraslado();
    return true;
  }

  // The move in progress of a container with a header: three lines (old header, new container, new header). It is
  // written to traslado.txt.tmp, checked by reading it, and renamed: traslado.txt only exists complete. It is never
  // written over another unresolved note.
  std::filesystem::path ruta_traslado_;
  bool EscribirTraslado(const std::filesystem::path& cab, const std::filesystem::path& dest,
                        const std::filesystem::path& dest_cab) {
    namespace fs = std::filesystem;
    std::error_code e;
    if (fs::exists(ruta_traslado_, e) || e) return false;
    const std::string texto =
        rex::path_to_utf8(cab) + "\n" + rex::path_to_utf8(dest) + "\n" + rex::path_to_utf8(dest_cab) + "\n";
    auto temporal = ruta_traslado_;
    temporal += ".tmp";
    FILE* f = std::fopen(rex::path_to_utf8(temporal).c_str(), "wb");
    if (!f) return false;
    const bool escrita = std::fwrite(texto.data(), 1, texto.size(), f) == texto.size();
    const bool cerrada = std::fclose(f) == 0;
    const auto leida = LeerNota(temporal);
    if (!escrita || !cerrada || !leida || *leida != texto) {
      fs::remove(temporal, e);
      return false;
    }
    fs::rename(temporal, ruta_traslado_, e);
    if (e) {
      std::error_code e2;
      fs::remove(temporal, e2);
      return false;
    }
    return true;
  }
  // Reads a whole note (every byte, without an error). nullopt if it could not.
  static std::optional<std::string> LeerNota(const std::filesystem::path& ruta) {
    std::error_code e;
    const auto bytes = std::filesystem::file_size(ruta, e);
    if (e || bytes > 64 * 1024) return std::nullopt;
    FILE* f = std::fopen(rex::path_to_utf8(ruta).c_str(), "rb");
    if (!f) return std::nullopt;
    std::string texto(size_t(bytes), '\0');
    const size_t leidos = bytes ? std::fread(texto.data(), 1, texto.size(), f) : 0;
    const bool error = std::ferror(f) != 0;
    std::fclose(f);
    if (error || leidos != bytes) return std::nullopt;
    return texto;
  }
  void QuitarTraslado() {
    std::error_code e;
    std::filesystem::remove(ruta_traslado_, e);
  }
  // At the start, before anything is moved: if a move was noted, its header goes with its container (if the container
  // arrived and the header did not). If the container was never moved the note is not needed (step 1 repeats all of
  // it). true = no note is pending; false = it is kept (it could not be read, checked or finished) and nothing else
  // may be moved.
  bool TerminarTrasladoCortado() {
    namespace fs = std::filesystem;
    std::error_code e;
    // A half-written note (.tmp) was never used: the container is not moved without traslado.txt.
    auto temporal = ruta_traslado_;
    temporal += ".tmp";
    fs::remove(temporal, e);
    e.clear();
    const bool hay = fs::exists(ruta_traslado_, e);
    if (e) return false;
    if (!hay) return true;
    const auto texto = LeerNota(ruta_traslado_);
    std::vector<std::string> lineas;
    if (texto) {
      size_t inicio = 0;
      for (size_t fin; (fin = texto->find('\n', inicio)) != std::string::npos; inicio = fin + 1) {
        lineas.push_back(texto->substr(inicio, fin - inicio));
      }
    }
    if (!texto || lineas.size() != 3 || texto->back() != '\n') {
      avisos_partidas_.push_back("la nota de traslado " + rex::path_to_utf8(ruta_traslado_) +
                                 " no se puede leer entera: se conserva");
      return false;
    }
    const auto cab = rex::to_path(lineas[0]);
    const auto dest = rex::to_path(lineas[1]);
    const auto dest_cab = rex::to_path(lineas[2]);
    std::error_code e1, e2, e3;
    const bool hay_cab = fs::exists(cab, e1);
    const bool hay_dest = fs::is_directory(dest, e2);
    const bool hay_dest_cab = fs::exists(dest_cab, e3);
    if (e1 || e2 || e3) return false;  // the note is kept and tried again at the next start
    if (hay_cab && hay_dest && !hay_dest_cab) {
      if (!Renombrar(cab, dest_cab)) return false;
    }
    fs::remove(ruta_traslado_, e);
    if (e) {
      avisos_partidas_.push_back("NO se pudo quitar la nota de traslado " + rex::path_to_utf8(ruta_traslado_));
      return false;
    }
    return true;
  }

  // A save with its header, as a set: -> saves/<folder> and saves/<folder>/<name>.header. If saves/<folder> is taken
  // only by the old copy, it is put aside (<folder>.copia_antigua) and step 4 resolves it.
  void MoverUnaPartida(const std::filesystem::path& partida, const std::filesystem::path& cab,
                       const std::filesystem::path& saves) {
    namespace fs = std::filesystem;
    const auto nombre = partida.filename().string();
    const auto dest = saves / CarpetaDeGuardado(nombre);
    std::error_code e1;
    const bool hay_cab = fs::exists(cab, e1);
    if (e1) {
      avisos_partidas_.push_back("no se mueve " + rex::path_to_utf8(partida) + ": no se pudo consultar su cabecera");
      return;
    }
    if (!PartidaConDatos(partida)) {
      // Read whole and with every file at 0 bytes: there is nothing to lose and it is removed (with its header). If
      // it could not be read, it is left as it is.
      if (PartidaVaciaComprobada(partida)) {
        std::error_code e3;
        const std::error_code e = BorrarArbol(partida);
        if (!e && hay_cab) fs::remove(cab, e3);
        avisos_partidas_.push_back((e ? "NO se pudo quitar la partida vacia " : "quitada la partida vacia (0 bytes) ") +
                                   rex::path_to_utf8(partida) +
                                   (!e && hay_cab && e3 ? " (NO se pudo quitar su cabecera)" : ""));
      } else {
        avisos_partidas_.push_back("no se mueve " + rex::path_to_utf8(partida) +
                                   ": no se ha podido leer entera; se deja como esta");
      }
      return;
    }
    std::error_code e2;
    const bool ocupado = fs::exists(dest, e2);
    if (e2) return;
    if (ocupado) {
      std::error_code e3;
      const bool ya_apartada = fs::exists(ApartadaDe(dest), e3);
      if (e3 || ya_apartada || !SoloCopiaAntigua(dest)) {
        avisos_partidas_.push_back("no se mueve " + rex::path_to_utf8(partida) + ": ya existe " +
                                   rex::path_to_utf8(dest) + "; se dejan las dos");
        return;
      }
      if (!Renombrar(dest, ApartadaDe(dest))) return;
    }
    // If it fails, the one put aside stays as it is: step 4 recovers the save from it (dest does not exist).
    MoverConjunto(partida, cab, dest, dest / (nombre + ".header"));
  }

  /*
   * The caches beside the NRO (<folder>/cache). From saves/cache and from nfsmw/cache (the SDK's, in the old
   * structure). ONLY what is surely a cache is moved: the SDK's shaders/ folder and the files of the pipeline
   * (Vulkan) and DKSH (deko3d) caches. Anything else (for example the actual/anterior of the old copy of a profile
   * called CACHE that could not be put aside) stays where it is and is reported: it never leaves saves and is never
   * deleted by date. A cache can be made again: if it is already in its new place, the latest stays.
   */
  static bool EsEntradaDeCache(const std::string& nombre) {
    const auto m = Minusculas(nombre);
    return m == "shaders" || m == "nfsmw_nativo_pipelines.bin" || m == "nfsmw_dksh.bin";
  }
  void MoverCacheNativa(const std::filesystem::path& vieja, const std::filesystem::path& nueva) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_directory(vieja, ec) || ec) return;
    std::vector<fs::directory_entry> entradas;
    if (!ListarCarpeta(vieja, entradas)) {
      avisos_partidas_.push_back("no se pudo leer " + rex::path_to_utf8(vieja) + ": la cache se deja como esta");
      return;
    }
    for (const auto& e : entradas) {
      const std::string nombre = e.path().filename().string();
      const auto destino = nueva / e.path().filename();
      if (!EsEntradaDeCache(nombre)) {
        avisos_partidas_.push_back("se deja " + rex::path_to_utf8(e.path()) + ": no es una cache conocida");
        continue;
      }
      std::error_code e1;
      if (EsDirectorio(e)) {
        if (fs::is_directory(destino, e1) && !e1) {
          ResolverCacheRepetida(e.path(), destino);
          MoverArbol(e.path(), destino);
        } else if (!e1) {
          Renombrar(e.path(), destino);
        }
        continue;
      }
      ResolverFicheroDeCache(e.path(), destino);
      std::error_code e2;
      if (fs::exists(e.path(), e2) && !e2) Renombrar(e.path(), destino);
    }
    QuitarCarpetasVacias(vieja);
  }
  // A cache file in both places: the latest stays (if the older is the destination's, it is deleted and then the
  // other is moved). On any error nothing is touched.
  void ResolverFicheroDeCache(const std::filesystem::path& origen, const std::filesystem::path& destino) {
    namespace fs = std::filesystem;
    std::error_code e1, e2, e3;
    if (!fs::is_regular_file(destino, e1) || e1 || !fs::is_regular_file(origen, e1) || e1) return;
    const auto t_viejo = fs::last_write_time(origen, e2);
    const auto t_nuevo = fs::last_write_time(destino, e3);
    if (e2 || e3) return;
    if (t_viejo > t_nuevo) {
      fs::remove(destino, e1);
    } else {
      fs::remove(origen, e1);
    }
    avisos_partidas_.push_back((e1 ? "NO se pudo resolver la cache repetida " : "cache repetida, se queda la mas "
                                                                                 "reciente: ") +
                               rex::path_to_utf8(destino));
  }
  // Inside shaders/ (all of it is SDK cache): repeated files, as ResolverFicheroDeCache.
  void ResolverCacheRepetida(const std::filesystem::path& vieja, const std::filesystem::path& nueva) {
    namespace fs = std::filesystem;
    std::vector<fs::directory_entry> entradas;
    if (!ListarCarpeta(vieja, entradas)) return;
    for (const auto& e : entradas) {
      const auto destino = nueva / e.path().filename();
      std::error_code e1;
      if (EsDirectorio(e)) {
        if (fs::is_directory(destino, e1) && !e1) ResolverCacheRepetida(e.path(), destino);
        continue;
      }
      ResolverFicheroDeCache(e.path(), destino);
    }
  }

  void OnConfigurePaths(rex::PathConfig& paths) override {
    ElegirCarpetaDePartidas(paths);  // 10/10
    if (!paths.game_data_root.empty()) {
      return;  // given on the command line; it takes precedence.
    }

    std::error_code ec;
    const auto carpeta = rex::filesystem::GetExecutableFolder();
    if (carpeta.empty() || !std::filesystem::is_directory(carpeta, ec)) {
      return;
    }

    // The executable's name, for the preferred case.
    std::filesystem::path preferida;
    std::vector<std::filesystem::path> otras;

    std::string yo;
    {
      const auto exe = rex::filesystem::GetExecutablePath();
      if (!exe.empty()) {
        yo = exe.stem().string();
        std::transform(yo.begin(), yo.end(), yo.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
      }
    }

    for (const auto& e : std::filesystem::directory_iterator(carpeta, ec)) {
      if (ec) break;
      if (!e.is_regular_file(ec)) continue;

      std::string ext = e.path().extension().string();
      std::transform(ext.begin(), ext.end(), ext.begin(),
                     [](unsigned char c) { return char(std::tolower(c)); });
      if (ext != ".iso") continue;

      std::string base = e.path().stem().string();
      std::transform(base.begin(), base.end(), base.begin(),
                     [](unsigned char c) { return char(std::tolower(c)); });

      if (!yo.empty() && base == yo) {
        preferida = e.path();
      } else {
        otras.push_back(e.path());
      }
    }

    if (!preferida.empty()) {
      paths.game_data_root = preferida;
    } else if (!otras.empty()) {
      std::sort(otras.begin(), otras.end());
      paths.game_data_root = otras.front();
    } else {
      // No ISO: an extracted folder next to it also works. The ISO patch
      // left --game_data_root accepting both.
      const auto extraida = carpeta / "game_root";
      if (std::filesystem::is_directory(extraida, ec)) {
        paths.game_data_root = extraida;
      }
    }
    // If nothing is found, it is left empty on purpose: the SDK gives its
    // own message, which is clearer than anything we could put here.
  }

  // ==========================================================================
  //  2. MANDATORY SETTINGS
  //
  //  So that plain "NFS_Most_Wanted.exe", without a single argument, starts
  //  just as well as with the usual long command line.
  //
  //  Only the settings not set explicitly are touched: HasNonDefaultValue
  //  tells "this is the factory default" from "someone asked for this". That
  //  way the command line and nfsmw.toml still take precedence.
  //
  //  WHY IN TWO DIFFERENT PLACES
  //  The readback_resolve cvar does not exist yet when logging starts: it is
  //  registered by the GPU plugin (rexgpu-xenos.dll), which is loaded later, in
  //  SetupPresentation. Setting it earlier would mean writing to a flag that
  //  does not exist yet. Hence:
  //
  //    OnPostInitLogging  -> gpu_plugin and mnk_mode, which belong to the runtime
  //                          and are already registered. And it has to be here,
  //                          because SetupPresentation reads gpu_plugin right after.
  //    OnPostSetup        -> readback_resolve, once the plugin has loaded and
  //                          before a single frame has been drawn.
  // ==========================================================================
  void OnPostInitLogging() override {
    // Mesa/NVK environment variables (nfsmw_mesa_entorno): the toml has already been read and Vulkan is
    // created later, in SetupPresentation.
    for (const auto& aviso : avisos_partidas_) {
      REXLOG_INFO("[guardado] {}", aviso);
    }
    // Environment variables of Mesa/NVK (nfsmw_mesa_entorno): the toml has been read and Vulkan is made later, in
    // SetupPresentation.
    nfsmw::entorno::AplicarEntornoMesa();
    // Internal resolution and FPS limit that work with the native renderer: passed to the video mode before
    // the game requests it, and the settings that do nothing are removed from the F4 menu.
    nfsmw::ajustes::AplicarAjustesGraficos();
    nfsmw::ajustes::OcultarAjustesSinEfecto();
    // Optional post-processing (Graficos/Posproceso) and antialiasing: the output pass picks them up live.
    nfsmw::ajustes::VigilarAjustesEnVivo();
    // Without a GPU plugin the screen stays black: the game runs, but the
    // runtime discards its graphics calls with "no GPU emulation loaded".
    PonerSiNadieLoPidio("gpu_plugin", "xenos");
#if defined(NFSMW_NATIVE_SHADER_LIBRARY)
    // VkDevice must be created with these capabilities; enabling them after
    // SetupPresentation does not change a device that already exists.
    PonerSiNadieLoPidio("vulkan_native_shader_features", "true");
#endif
#if !REX_PLATFORM_SWITCH
    // Keyboard and mouse in addition to the gamepad. The Switch has neither:
    // the synthetic device would only shadow the libnx controllers.
    PonerSiNadieLoPidio("mnk_mode", "true");
#endif
  }

  // The font of the settings menu and of the performance panels.
  void OnConfigureFonts(ImFontAtlas* atlas) override {
    nfsmw::menu::ConfigurarFuente(atlas);
#if defined(NFSMW_MOTOR_BASE)
    nfsmw::menu_base::Preparar();
    blur::AddGameMenuFonts(atlas);
#endif
  }

#if defined(NFSMW_MOTOR_BASE)
  // The menu of renut_nx_ultimate_base, made as its application does (renut_app.h). Closed, it asks for no frames.
  void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {
    game_menu_ = std::make_unique<blur::GameMenuDialog>(drawer, config_path(), [this] { return runtime(); },
                                                        [this] { return immediate_drawer(); });
    // The cheat menu (L + R + Left): the same dialog with its own rows.
    nfsmw::trucos::Arrancar(config_path(), [this] {
      app_context().CallInUIThreadDeferred([this] {
        if (game_menu_) game_menu_->OpenCheats();
      });
    });
    // The new version notice (L + R + Down) and its download.
    actualizacion_.reset(nfsmw::actualizacion::CrearDialogo(
        drawer, config_path(), [this] { return game_menu_ ? game_menu_->LanguageRow() : 0; },
        [this] {
          app_context().CallInUIThreadDeferred([this] {
            if (window()) window()->RequestClose();
          });
        }));
    // "Link with MEGA" (the row of the Music tab opens this window in place of the menu).
    vincular_.reset(nfsmw::vincular::CrearDialogo(
        drawer, config_path(), [this] { return game_menu_ ? game_menu_->LanguageRow() : 0; },
        [this] {
          if (game_menu_) game_menu_->Toggle();
        },
        [this] {
          app_context().CallInUIThreadDeferred([this] {
            if (window()) window()->RequestClose();
          });
        }));
    if (!nfsmw::actualizacion::HayShaders(game_menu_->LanguageRow())) {
      app_context().CallInUIThreadDeferred([this] {
        if (window()) window()->RequestClose();
      });
    }
  }
  std::unique_ptr<blur::GameMenuDialog> game_menu_;
  std::unique_ptr<rex::ui::ImGuiDialog> actualizacion_;
  std::unique_ptr<rex::ui::ImGuiDialog> vincular_;
#endif

  void OnPostSetup() override {
    nfsmw::menu::Registrar();
    nfsmw::panel_perfil::Registrar();
#if defined(NFSMW_NATIVE_SHADER_LIBRARY)
    nfsmw::native::IniciarBibliotecaShaders();
#endif
    // This is not a preference, it is a fix. The game computes its exposure
    // by measuring the average brightness of the scene and reading that value
    // back on the CPU. That readback is disabled by default ("none"), so the
    // game receives garbage, concludes that the scene is extremely dark and
    // raises the exposure to the maximum: washed-out image and a blown-out sun.
    PonerSiNadieLoPidio("readback_resolve", "fast");

    // FPS counter for the F3 overlay, see below.
    SetGuestFrameStats([this] { return MuestreaFotograma(); });

    // Hang watchdog, see below.
    ArrancarVigilante();

    // PNG captures for the native renderer tests (nfsmw_captura_cada_s;
    // off by default). It works the same with emulation, for comparison.
    nfsmw::captura::Arrancar([this]() -> rex::ui::Presenter* {
      const auto* rt = runtime();
      const auto* grafico = rt ? rt->graphics_system() : nullptr;
      return grafico ? grafico->presenter() : nullptr;
    });

    // Sampling CPU profiler, PC only (nfsmw_perfil_pc_desde_s; off by default).
    nfsmw::perfil_pc::Arrancar();

    // nfsmw-nx (2026-12-03, rebase): the base's PGO-instrumented build (BANJO_PGO=generate) saves its counts to pgo/
    // every 2 minutes, as the base's app does (renut_app.h); nothing in any other build.
    banjo::pgo::Start();
  }

  // nfsmw-nx (2026-12-03, rebase): the PGO-instrumented build also saves its counts when the game loses focus (HOME
  // menu: it may be closed from there), as the base's app does.
  void OnWindowFocusChanged(bool focused) override {
    if (!focused) banjo::pgo::DumpNow();
  }

  void OnShutdown() override {
#if defined(NFSMW_MOTOR_BASE)
    vincular_.reset();
    actualizacion_.reset();
    game_menu_.reset();  // before the SDK's ImGuiDrawer (port 269)
#endif
    if (nfsmw::deko3d_d3d::Activo()) {
      nfsmw::deko3d_d3d::Parar();  // 19/10 (Deko3D-NFSMW)
    }
    nfsmw::perfil_pc::Parar();
    nfsmw::captura::Parar();
    PararVigilante();
    banjo::pgo::Stop();  // nfsmw-nx (rebase): the PGO build's last counts
  }

 private:
  static void PonerSiNadieLoPidio(const char* nombre, const char* valor) {
    if (rex::cvar::GetFlagInfo(nombre) == nullptr) {
      REXLOG_DEBUG("Ajuste '{}' no registrado todavia; no lo toco.", nombre);
      return;
    }
    if (rex::cvar::HasNonDefaultValue(nombre)) {
      return;  // set explicitly: do not override it.
    }
    if (rex::cvar::SetFlagByName(nombre, valor)) {
      REXLOG_DEBUG("Ajuste por defecto de la build portable: {} = {}", nombre, valor);
    }
  }

  // ==========================================================================
  //  3. FPS COUNTER FOR THE F3 OVERLAY
  //
  //  In a Release build, F3 opens an empty box that only says "Debug". There
  //  are two separate causes and both were closed doors:
  //
  //    1. Almost the whole panel lives inside #ifdef REXGLUE_ENABLE_PERF_COUNTERS,
  //       and the SDK's CMakeLists says
  //         add_compile_definitions($<$<NOT:$<CONFIG:Release>>:REXGLUE_ENABLE_PERF_COUNTERS>)
  //       so in Release the define is not applied. That is on purpose:
  //       "compiled out in Release", says its comment.
  //
  //    2. The "Guest: X FPS" line is not inside that #ifdef. It only needs
  //       someone to register a provider with SetGuestFrameStats, and nothing in
  //       the SDK calls it: it is an API the app has to use.
  //
  //  (2) is the door that can be opened without touching the SDK.
  //
  //  WHAT IT MEASURES: the game's frames, counted in the
  //  Swap hook (g_nfsmw_fotogramas_juego, nfsmw_d3d_trace.cpp). An earlier
  //  version measured how often the overlay drew, and with a menu open the UI
  //  thread repaints nonstop: it showed ~60 FPS with the game at 4 or stopped.
  //
  //  The provider is called by the overlay's OnDraw on every repaint. It is
  //  recomputed at most once per second from the frames of that window, and
  //  smoothed a little (averaged with the previous window) so it is readable.
  // ==========================================================================
  rex::ui::FrameStats MuestreaFotograma() {
    extern std::atomic<uint64_t> g_nfsmw_fotogramas_juego;
    using Reloj = std::chrono::steady_clock;
    const auto ahora = Reloj::now();
    const uint64_t total = g_nfsmw_fotogramas_juego.load(std::memory_order_relaxed);
    stats_.frame_count = total > 0 ? total : 1;  // the overlay does not draw if this is 0
    // The same number as the log's [fotogramas] line (frames of the last finished second); the count below only until
    // the first second ends.
    if (const uint32_t segundo = nfsmw::contador::FotogramasUltimoSegundo()) {
      stats_.fps = double(segundo);
      stats_.frame_time_ms = 1000.0 / double(segundo);
      return stats_;
    }

    if (!tiene_anterior_) {
      tiene_anterior_ = true;
      ultimo_ = ahora;
      fotogramas_ = total;
      return stats_;
    }
    const double dt_ms =
        std::chrono::duration<double, std::milli>(ahora - ultimo_).count();
    if (dt_ms < 500.0) {
      return stats_;
    }
    const uint64_t hechos = total - fotogramas_;
    ultimo_ = ahora;
    fotogramas_ = total;

    if (hechos == 0) {
      // The game has not presented anything in the whole window.
      suave_ms_ = 0.0;
      stats_.fps = 0.0;
      stats_.frame_time_ms = dt_ms;
      return stats_;
    }
    const double ms_por_fotograma = dt_ms / double(hechos);
    // After a long time with the overlay closed, the previous window is useless.
    suave_ms_ = ms_por_fotograma;
    stats_.frame_time_ms = suave_ms_;
    stats_.fps = 1000.0 / suave_ms_;
    return stats_;
  }

  // ==========================================================================
  //  4. HANG WATCHDOG
  //
  //  THE PROBLEM IT SOLVES
  //  When returning to the menu the game freezes, and absolutely nothing
  //  shows up in the log: no error, no kernel call, no graphics command.
  //  Total silence until the window is closed. That rules out an exception
  //  or an unregistered function (those are visible) and leaves a single
  //  explanation: all the game's threads are stopped at once, waiting for
  //  something that never arrives.
  //
  //  And a deadlock cannot be diagnosed from the log, because what defines
  //  it is precisely that nothing gets written anymore. The threads have to
  //  be asked directly.
  //
  //  HOW IT WORKS, AND WHY IT NEEDS NO NOTIFICATION
  //  A separate thread looks at all guest threads once per second and records
  //  two registers of each one:
  //
  //    lr  where the current function would return to. It changes constantly
  //        in code that makes progress.
  //    r1  the stack pointer. Same.
  //
  //  If for several seconds in a row no thread has moved either of the two,
  //  the game is not slow: it is stopped. Then the table is dumped.
  //
  //  The advantage of measuring it this way is that it depends on nothing:
  //  not on the frame counter (which only runs with the overlay open), not on
  //  the game calling the kernel, not on the graphics thread staying alive.
  //  If everything stops, it shows precisely because everything stops.
  //
  //  WHAT THE DUMP GIVES
  //  For each thread: its entry address (which tells which thread it is), lr,
  //  r1 and r13. With that, a thread that waits (lr stuck in a kernel wait
  //  function) can be told apart from one that spins (lr jumping between two
  //  or three addresses). And since it is dumped every 15 seconds while it
  //  lasts, it shows whether something moves very slowly or not at all.
  //
  //  COST WHEN NOTHING HAPPENS
  //  One pass per second reading two integers per thread. Negligible.
  //
  //  It lives in the app and not in the SDK on purpose: that way it can be
  //  changed without rebuilding the whole SDK, and it does not impose a
  //  watchdog thread on anyone else.
  // ==========================================================================

  // While the deko3d renderer compiles the missing shaders, the progress bar (nfsmw_progreso_shaders.h). Once a
  // session; the dialog closes by itself.
  void MirarProgresoShaders() {
    if (dialogo_progreso_pedido_ || !nfsmw::progreso_shaders::Activo()) {
      return;
    }
    dialogo_progreso_pedido_ = true;
    app_context().CallInUIThreadDeferred([this] {
      if (nfsmw::progreso_shaders::Activo() && imgui_drawer()) {
        new nfsmw::progreso_shaders::DialogoProgreso(imgui_drawer());  // deletes itself when closed
      }
    });
  }
  bool dialogo_progreso_pedido_ = false;  // only the watchdog touches it

  // The audio panel (nfsmw_panel_audio.h). It is made when nfsmw_panel_audio is turned on in the menu and the dialog
  // deletes itself when it is turned off; g_abierto stays true from the request until the deletion.
  void MirarPanelAudio() {
    if (!nfsmw::panel_audio::Activo() || nfsmw::panel_audio::g_abierto.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    app_context().CallInUIThreadDeferred([this] {
      if (nfsmw::panel_audio::Activo() && imgui_drawer()) {
        new nfsmw::panel_audio::DialogoPanel(imgui_drawer());  // deletes itself when closed
      } else {
        nfsmw::panel_audio::g_abierto.store(false, std::memory_order_release);
      }
    });
  }

  void ArrancarVigilante() {
    nfsmw::panel_audio::Seguir();  // before the thread, which already reads the atomic copy
    vigilante_activo_ = true;
    vigilante_ = std::thread([this] { VigilanteMain(); });
  }

  void PararVigilante() {
    vigilante_activo_ = false;
    if (vigilante_.joinable()) {
      vigilante_.join();
    }
  }

  // Dump of the thread table. 'grave' decides whether it goes out as an error (when
  // it is a real alarm) or as debug (the routine snapshots).
  template <typename Lista>
  static void VolcarHilos(const Lista& hilos, bool grave) {
    for (auto& h : hilos) {
      const auto* cp = h->creation_params();
      auto* estado = h->thread_state();
      if (estado && estado->context()) {
        const auto& c = *estado->context();
        if (grave) {
          REXLOG_ERROR("[vigilante]   hilo id=0x{:X} entrada=0x{:08X} principal={} corriendo={} | "
                       "lr=0x{:08X} r1=0x{:08X} r13=0x{:08X} r3=0x{:08X} ctr=0x{:08X} "
                       "ultimo_indirecto=0x{:08X}",
                       h->thread_id(), cp->start_address, h->main_thread(), h->is_running(),
                       static_cast<uint32_t>(c.lr), c.r1.u32, c.r13.u32, c.r3.u32, c.ctr.u32,
                       c.last_indirect_target);
        } else {
          REXLOG_DEBUG("[vigilante]   hilo id=0x{:X} entrada=0x{:08X} principal={} corriendo={} | "
                       "lr=0x{:08X} r1=0x{:08X} r13=0x{:08X} r3=0x{:08X} ctr=0x{:08X} "
                       "ultimo_indirecto=0x{:08X}",
                       h->thread_id(), cp->start_address, h->main_thread(), h->is_running(),
                       static_cast<uint32_t>(c.lr), c.r1.u32, c.r13.u32, c.r3.u32, c.ctr.u32,
                       c.last_indirect_target);
        }
      } else {
        REXLOG_DEBUG("[vigilante]   hilo id=0x{:X} entrada=0x{:08X} sin contexto", h->thread_id(),
                     cp->start_address);
      }
    }
  }

  void VigilanteMain() {
    using Reloj = std::chrono::steady_clock;

    // How many seconds in a row without anything moving before raising the
    // alarm. Five is generous: this game at 10 fps still moves registers
    // a hundred times per second, so five still seconds are not slowness.
    constexpr int kSegundosParaSospechar = 5;
    constexpr int kSegundosEntreVolcados = 15;

    uint64_t firma_anterior = 0;
    int quietos = 0;
    int desde_ultimo_volcado = 0;
    int desde_instantanea = 0;
    bool avisado = false;
    int volcados_pilas = 0;  // logs/pilas_N.txt on PC (nfsmw_perfil_pc.cpp)

    while (vigilante_activo_) {
      std::this_thread::sleep_for(std::chrono::seconds(1));
      if (!vigilante_activo_) break;
      MirarProgresoShaders();
      MirarPanelAudio();

      auto* kernel = rex::system::kernel_state();
      if (!kernel) continue;

      auto hilos = kernel->object_table()->GetObjectsByType<rex::system::XThread>();
      if (hilos.empty()) continue;

      // A signature of "where everyone is". It does not need to be a
      // good hash: it only has to change if some register changes.
      //
      // Watch the order. The first version of this multiplied and mixed
      // on the fly, walking the list as it came. And GetObjectsByType does
      // not guarantee the order: in the real dumps the threads came out
      // shuffled from one round to the next, and even repeated (0x6 appeared
      // twice). So the signature changed on its own even when nothing moved,
      // and the alarm never fired in the real hang. The only thing that
      // helped at all was the periodic snapshots further down.
      //
      // The fix is to put each thread in a map keyed by its id: the map sorts
      // itself, so the shuffling no longer matters, and a repeated id
      // overwrites instead of being counted twice. Only then is it mixed.
      std::map<uint32_t, uint64_t> por_hilo;
      for (auto& h : hilos) {
        auto* estado = h->thread_state();
        if (!estado || !estado->context()) continue;
        const auto& c = *estado->context();
        por_hilo[h->thread_id()] =
            static_cast<uint64_t>(c.lr) ^ (static_cast<uint64_t>(c.r1.u32) << 20) ^
            (static_cast<uint64_t>(c.r3.u32) << 40);
      }

      uint64_t firma = 1469598103934665603ull;
      for (const auto& [id_hilo, huella] : por_hilo) {
        firma = (firma ^ id_hilo) * 1099511628211ull;
        firma = (firma ^ huella) * 1099511628211ull;
      }
      // Cutscenes with FFmpeg (nfsmw_video_nativo.cpp): the video player threads wait almost all the time
      // in the same place and the signature may not change even though the video advances. On PC the alarm
      // fired during attract_movie with the video at 30 frames/s and the audio without gaps.
      firma = (firma ^ nfsmw::video_nativo::FotogramasNativos()) * 1099511628211ull;
      // Native renderer swaps. With the blocking waits (nfsmw_espera_anillo.cpp and
      // nfsmw_espera_fotograma.cpp) the main thread and the D3D thread sleep almost the whole frame in the
      // same place, and the signature may not change even though the game keeps drawing: the alarm fired
      // in the menus of a PC race test with the PM4 ring thread drawing (118,332 draws in those 10 s).
      firma = (firma ^ nfsmw::nativo::SwapsNativos()) * 1099511628211ull;
      // nfsmw-nx (2026-12-03, rebase): the 287 renderer's Swaps (banjo_renut_tuning.cpp, FotogramasJuego).
      firma = (firma ^ banjo::renut_gpu::FotogramasJuego()) * 1099511628211ull;

      // PERIODIC SNAPSHOT, WHATEVER HAPPENS.
      //
      // The alarm above only fires if nothing moves, and it turned out that
      // the hang being chased is not of that kind: the registers kept
      // changing, meaning the game runs code but makes no progress. A tight
      // loop waiting for something that never arrives looks just as stuck
      // from outside, and yet the alarm does not catch it.
      //
      // That is what this is for: every ten seconds it records where each
      // thread is, whether there is a problem or not. When the game freezes,
      // two or three snapshots of the bad stretch remain, and if lr cycles
      // between the same two or three addresses, there is the loop.
      //
      // It logs at debug level (no noise in normal use) and it is a few
      // lines every ten seconds.
      if (++desde_instantanea >= 10) {
        desde_instantanea = 0;
        REXLOG_DEBUG("[vigilante] instantanea: {} hilos del juego", hilos.size());
        VolcarHilos(hilos, false);
      }

      if (firma != firma_anterior) {
        if (avisado) {
          REXLOG_WARN("[vigilante] el juego ha vuelto a moverse despues de {} s parado.", quietos);
          avisado = false;
        }
        firma_anterior = firma;
        quietos = 0;
        desde_ultimo_volcado = 0;
        continue;
      }

      ++quietos;
      ++desde_ultimo_volcado;
      if (quietos < kSegundosParaSospechar) continue;
      if (avisado && desde_ultimo_volcado < kSegundosEntreVolcados) continue;
      desde_ultimo_volcado = 0;

      REXLOG_ERROR("[vigilante] {} s sin que se mueva ni un registro en ninguno de los {} hilos "
                   "del juego. Esto no es lentitud: esta parado.",
                   quietos, hilos.size());
      VolcarHilos(hilos, true);
      // And the stacks of every thread in the process, host ones included (ring, audio, copies): on PC it
      // writes logs/pilas_N.txt (nfsmw_perfil_pc.cpp). Only on the first two alarms.
      if (volcados_pilas < 2) {
        ++volcados_pilas;
        nfsmw::perfil_pc::VolcarPilas("vigilante");
      }
      avisado = true;
    }
  }

  rex::ui::FrameStats stats_{};
  std::chrono::steady_clock::time_point ultimo_{};
  double suave_ms_ = 0.0;
  uint64_t fotogramas_ = 0;
  bool tiene_anterior_ = false;

  std::thread vigilante_;
  std::atomic<bool> vigilante_activo_{false};
};
