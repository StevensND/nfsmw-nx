//nfsmw - backups of the saves from the menu's Saves tab. See nfsmw_copias_partidas.h.
//
// SAFETY
//   - A copy is made with the SDK's copy lock held (CerrojoCopiasPartidas) and only if the game has no save open: while
//     it lasts the game cannot open, create or delete a save, so what is copied is a stable set. It is written to
//     <date>.tmp, each file is read back whole and compared, and only then is it renamed to <date>. A .tmp is a
//     half-made copy and is removed at the start.
//   - Restoring goes in phases and can be taken up again:
//       backups/restore.txt        asked for from the menu (written to .tmp and renamed: a new request that fails does
//                                  not overwrite the previous one);
//       <copy>.restaurando         the copy, prepared and checked;
//       backups/restore.aplicando  the prepared one is ready and the change starts: the current profile is put aside as
//                                  <now>_before_restore and the prepared one takes its place.
//     With restore.aplicando, a start only finishes what is left: if the prepared one is gone and the profile is there,
//     the restore is done and is never repeated.
//   - A record that cannot be read is not "no record": everything is kept and it is reported.
//   - All with error_code and no exceptions. On an error nothing of the user's is deleted.
//   - Only the UI thread touches the tab's state; the start runs before it exists.

#include "nfsmw_copias_partidas.h"

#include <rex/filesystem.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xam/content_manager.h>
#include <rex/logging.h>

#include "../game_menu.h"
#include "../game_menu_text.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>

namespace nfsmw::copias {
namespace {

namespace fs = std::filesystem;

constexpr const char* kCarpetaCopias = "backups";
constexpr const char* kFicheroPedida = "restore.txt";
constexpr const char* kFicheroAplicando = "restore.aplicando";
constexpr std::string_view kSufijoTemporal = ".tmp";
constexpr std::string_view kSufijoRestaurando = ".restaurando";
constexpr std::string_view kSufijoApartada = ".copia_antigua";

std::string Minusculas(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool AcabaEn(const std::string& s, std::string_view sufijo) {
  return s.size() > sufijo.size() && s.compare(s.size() - sufijo.size(), sufijo.size(), sufijo) == 0;
}

// The SDK's own rule (content_manager.cpp, CarpetaDeGuardado), as in nfsmw_app.h: a profile with a reserved name
// lives in "perfil_<name>".
bool Reservado(const std::string& nombre) {
  const auto m = Minusculas(nombre);
  return m == "achievements" || m == "cache" || m == "backups" || (m.size() >= kSufijoApartada.size() &&
                                                                     AcabaEn(m, kSufijoApartada));
}
std::string NombreDeCarpeta(const std::string& carpeta) {
  constexpr std::string_view kPrefijo = "perfil_";
  if (carpeta.size() > kPrefijo.size() && carpeta.compare(0, kPrefijo.size(), kPrefijo) == 0) {
    const auto nombre = carpeta.substr(kPrefijo.size());
    if (Reservado(nombre)) return nombre;
  }
  return carpeta;
}

// A folder name that comes from a record or from the SD card: no separators and no "..", so it cannot leave backups.
bool NombreSeguro(const std::string& s) {
  return !s.empty() && s != "." && s != ".." && s.find_first_of("/\\:") == std::string::npos;
}

bool EsDirectorio(const fs::path& p) {
  std::error_code e;
  return fs::is_directory(p, e) && !e;
}

// Lists a folder. false on any error, the last step's too (the list would be partial).
bool Listar(const fs::path& carpeta, std::vector<fs::directory_entry>& salida) {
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

// std::filesystem::remove_all fails on the Switch (it deletes while it walks). First the whole folder is listed and
// then deleted, each folder after its contents. Leaves the first error in e.
void BorrarArbol(const fs::path& ruta, std::error_code& e) {
  e.clear();
  const auto estado = fs::symlink_status(ruta, e);
  if (e) {
    if (e.value() == int(std::errc::no_such_file_or_directory)) e.clear();
    return;
  }
  if (fs::is_directory(estado)) {
    std::vector<fs::directory_entry> entradas;
    if (!Listar(ruta, entradas)) {
      e = std::make_error_code(std::errc::io_error);
      return;
    }
    for (const auto& entrada : entradas) {
      BorrarArbol(entrada.path(), e);
      if (e) return;
    }
  }
  fs::remove(ruta, e);
}

// Reads a whole file: exactly the bytes its size says, without an error and with nothing after them.
std::optional<std::string> LeerFichero(const fs::path& ruta) {
  std::error_code e;
  if (!fs::is_regular_file(ruta, e) || e) return std::nullopt;
  const auto tamano = fs::file_size(ruta, e);
  if (e) return std::nullopt;
  std::ifstream f(ruta, std::ios::binary);
  if (!f) return std::nullopt;
  std::string datos(size_t(tamano), '\0');
  if (tamano > 0) {
    f.read(datos.data(), std::streamsize(tamano));
    if (!f || uint64_t(f.gcount()) != tamano) return std::nullopt;
  }
  if (f.peek() != std::ifstream::traits_type::eof() || f.bad()) return std::nullopt;
  return datos;
}

bool EscribirFichero(const fs::path& ruta, const std::string& datos) {
  {
    std::ofstream f(ruta, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(datos.data(), std::streamsize(datos.size()));
    f.flush();
    if (!f) return false;
    f.close();
    if (f.fail()) return false;
  }
  const auto vuelta = LeerFichero(ruta);
  return vuelta && *vuelta == datos;
}

// Writes to <path>.tmp and renames it over: what was in <path> is only replaced by something complete.
bool EscribirSustituyendo(const fs::path& ruta, const std::string& datos) {
  auto temporal = ruta;
  temporal += std::string(kSufijoTemporal);
  std::error_code e;
  if (!EscribirFichero(temporal, datos)) {
    fs::remove(temporal, e);
    return false;
  }
  fs::rename(temporal, ruta, e);
  if (e) {
    std::error_code e2;
    fs::remove(temporal, e2);
    return false;
  }
  return true;
}

// Copies the source tree to the destination (which must not exist) and checks each file by reading it whole again.
// The menu's copies are made with the SDK's lock held; the start's, before the game runs.
bool CopiarComprobado(const fs::path& origen, const fs::path& destino, std::string& error) {
  std::error_code e;
  if (!fs::create_directories(destino, e) || e) {
    error = "cannot create " + rex::path_to_utf8(destino);
    return false;
  }
  std::vector<fs::directory_entry> entradas;
  if (!Listar(origen, entradas)) {
    error = "cannot read " + rex::path_to_utf8(origen);
    return false;
  }
  for (const auto& entrada : entradas) {
    const auto a = destino / entrada.path().filename();
    if (EsDirectorio(entrada.path())) {
      if (!CopiarComprobado(entrada.path(), a, error)) return false;
      continue;
    }
    const auto datos = LeerFichero(entrada.path());
    if (!datos || !EscribirFichero(a, *datos)) {
      error = "cannot copy " + rex::path_to_utf8(entrada.path());
      return false;
    }
  }
  return true;
}

std::string FechaHora() {
  const std::time_t ahora = std::time(nullptr);
  std::tm tm{};
#if defined(_WIN32)
  localtime_s(&tm, &ahora);
#else
  localtime_r(&ahora, &tm);
#endif
  char texto[32];
  std::strftime(texto, sizeof(texto), "%Y-%m-%d_%H-%M-%S", &tm);
  return texto;
}

// A new folder inside base that does not exist yet (date, date_2, date_3...). nullopt on any error when checking
// (another name is only tried if the previous one really exists), with a limit.
std::optional<std::string> NombreLibre(const fs::path& base, const std::string& nombre) {
  std::string libre = nombre;
  for (int n = 2; n <= 1000; ++n) {
    bool hay = false;
    for (const auto& sufijo : {std::string(), std::string(kSufijoTemporal), std::string(kSufijoRestaurando)}) {
      std::error_code e;
      hay = hay || fs::exists(base / rex::to_path(libre + sufijo), e);
      if (e) return std::nullopt;
    }
    if (!hay) return libre;
    libre = nombre + "_" + std::to_string(n);
  }
  return std::nullopt;
}

// The save of a profile's folder (or of a copy) can be read whole and is not empty.
bool PartidaLeible(const fs::path& carpeta, const std::string& carpeta_perfil) {
  const auto datos = LeerFichero(carpeta / rex::to_path(NombreDeCarpeta(carpeta_perfil)));
  return datos && !datos->empty();
}

uint64_t BytesDe(const fs::path& carpeta) {
  uint64_t total = 0;
  std::error_code e;
  fs::recursive_directory_iterator it(carpeta, e);
  if (e) return 0;
  for (; it != fs::recursive_directory_iterator(); it.increment(e)) {
    if (e) break;
    std::error_code e2;
    if (it->is_regular_file(e2)) total += it->file_size(e2);
  }
  return total;
}

// A restore record (restore.txt or restore.aplicando): two lines, the profile's folder and the copy.
enum class Registro { kAusente, kIlegible, kValido };
struct Peticion {
  Registro estado = Registro::kAusente;
  std::string carpeta;
  std::string copia;
};

Peticion LeerPeticion(const fs::path& ruta) {
  Peticion p;
  std::error_code e;
  const bool hay = fs::exists(ruta, e);
  if (e) {
    p.estado = Registro::kIlegible;
    return p;
  }
  if (!hay) return p;
  p.estado = Registro::kIlegible;
  const auto texto = LeerFichero(ruta);
  if (!texto) return p;
  const size_t salto = texto->find('\n');
  if (salto == std::string::npos) return p;
  const size_t fin = texto->find('\n', salto + 1);
  if (fin == std::string::npos || fin + 1 != texto->size()) return p;
  p.carpeta = texto->substr(0, salto);
  p.copia = texto->substr(salto + 1, fin - salto - 1);
  if (!NombreSeguro(p.carpeta) || !NombreSeguro(p.copia)) return p;
  p.estado = Registro::kValido;
  return p;
}

// ------------------------------------------------------------------------------------------------------------------
// The achievements. They are the console's (saves/achievements/454107D9.toml, the SDK's achievement_manager.cpp), not a
// profile's. Each backup has its own beside it, in backups/<profile>/<date>.achievements.toml: a file and not a folder
// inside the backup, which so stays exactly the profile's folder, and 2.0.0, which only looks at folders, reads it the
// same. A restore ADDS them to those there are (with the oldest date of each one): going back to an older save never
// takes an achievement away.
// ------------------------------------------------------------------------------------------------------------------
using Logros = std::map<uint32_t, uint64_t>;  // identifier -> date (FILETIME)

fs::path RutaLogros(const fs::path& base, const std::string& copia) {
  return base / rex::to_path(copia + ".achievements.toml");
}
fs::path RutaLogrosDelJuego(const fs::path& saves) { return saves / "achievements" / "454107D9.toml"; }

// The achievements file, in the format the SDK writes. Empty when there is none; nullopt when it cannot be read or
// understood.
std::optional<Logros> LeerLogros(const fs::path& ruta) {
  std::error_code e;
  const bool hay = fs::exists(ruta, e);
  if (e) return std::nullopt;
  Logros logros;
  if (!hay) return logros;
  const auto texto = LeerFichero(ruta);
  if (!texto) return std::nullopt;
  std::istringstream lineas(*texto);
  std::string linea;
  uint32_t id = 0;
  bool en_logro = false;
  while (std::getline(lineas, linea)) {
    while (!linea.empty() && (linea.back() == '\r' || linea.back() == ' ')) linea.pop_back();
    if (linea.empty() || linea[0] == '#') continue;
    unsigned long long fecha = 0;
    int leido = 0;
    if (std::sscanf(linea.c_str(), "[unlocked.%u]%n", &id, &leido) == 1 && size_t(leido) == linea.size()) {
      en_logro = true;
      logros.emplace(id, 0);
    } else if (en_logro && std::sscanf(linea.c_str(), "filetime = %llu%n", &fecha, &leido) == 1 &&
               size_t(leido) == linea.size()) {
      logros[id] = fecha;
    } else {
      return std::nullopt;
    }
  }
  return logros;
}

std::string TextoLogros(const Logros& logros) {
  std::string texto = "# Achievement unlock state - managed by ReXGlue runtime\n\n";
  for (const auto& [id, fecha] : logros) {
    texto += "[unlocked." + std::to_string(id) + "]\nfiletime = " + std::to_string(fecha) + "\n\n";
  }
  return texto;
}

void Sumar(Logros& a, const Logros& b) {
  for (const auto& [id, fecha] : b) {
    const auto [it, nuevo] = a.emplace(id, fecha);
    if (!nuevo && fecha != 0 && (it->second == 0 || fecha < it->second)) it->second = fecha;
  }
}

// The achievements unlocked, from the game's memory: the file may be being written at that moment.
Logros LogrosConseguidos() {
  Logros logros;
  auto* nucleo = REX_KERNEL_STATE();
  if (!nucleo) return logros;
  const auto& gestor = nucleo->achievements();
  for (const auto& info : gestor.ListAchievements()) {
    if (gestor.IsUnlocked(info.id)) logros.emplace(info.id, gestor.GetUnlockTime(info.id));
  }
  return logros;
}

// At the start, with the save already restored and before the SDK reads the achievements. It can be repeated without
// changing anything. false: it has to be tried again at the next start.
bool RestaurarLogros(const fs::path& saves, const Peticion& p, std::vector<std::string>& avisos) {
  const auto de_la_copia = LeerLogros(RutaLogros(saves / kCarpetaCopias / rex::to_path(p.carpeta), p.copia));
  if (!de_la_copia) {
    avisos.push_back("los logros de la copia " + p.copia + " no se pueden leer: los actuales se quedan como estan");
    return true;
  }
  if (de_la_copia->empty()) return true;
  const auto ruta = RutaLogrosDelJuego(saves);
  auto temporal = ruta;
  temporal += std::string(kSufijoTemporal);
  const auto actuales = LeerLogros(ruta);
  if (!actuales) {
    avisos.push_back("los logros actuales no se pueden leer: no se tocan");
    return true;
  }
  Logros todos = *actuales;
  // A cut between removing the file and putting the new one (here or in the SDK) leaves the achievements in the .tmp.
  if (const auto a_medias = LeerLogros(temporal)) Sumar(todos, *a_medias);
  Sumar(todos, *de_la_copia);
  if (todos == *actuales) return true;
  const std::string texto = TextoLogros(todos);
  std::error_code e;
  fs::create_directories(ruta.parent_path(), e);
  if (!EscribirFichero(temporal, texto)) {
    avisos.push_back("no se pudieron escribir los logros; se reintenta al arrancar");
    return false;
  }
  fs::remove(ruta, e);  // on the SD card, rename does not replace a file that exists
  fs::rename(temporal, ruta, e);
  if (e) {
    avisos.push_back("no se pudieron poner los logros (estan en " + rex::path_to_utf8(temporal) +
                     "); se reintenta al arrancar");
    return false;
  }
  avisos.push_back("logros: habia " + std::to_string(actuales->size()) + ", la copia tenia " +
                   std::to_string(de_la_copia->size()) + ", quedan " + std::to_string(todos.size()));
  return true;
}

fs::path RutaPreparada(const fs::path& copias, const Peticion& p) {
  return copias / rex::to_path(p.carpeta) / rex::to_path(p.copia + std::string(kSufijoRestaurando));
}

// With restore.aplicando: finishes what is left. Returns true if the restore is done (and the record can go); false
// if it has to be kept for the next start.
bool TerminarRestauracion(const fs::path& saves, const Peticion& p, std::vector<std::string>& avisos) {
  const auto copias = saves / kCarpetaCopias;
  const auto base = copias / rex::to_path(p.carpeta);
  const auto preparada = RutaPreparada(copias, p);
  const auto perfil = saves / rex::to_path(p.carpeta);
  std::error_code e1, e2;
  const bool hay_preparada = fs::exists(preparada, e1);
  const bool hay_perfil = fs::exists(perfil, e2);
  if (e1 || e2) {
    avisos.push_back("restauracion de " + p.carpeta + " pendiente: no se pudo consultar; se reintenta al arrancar");
    return false;
  }
  if (!hay_preparada) {
    if (hay_perfil) return true;  // already in its place (a cut before the record was removed)
    avisos.push_back("restauracion de " + p.carpeta + " sin terminar: no estan ni el perfil ni la copia preparada; el "
                     "perfil anterior esta en " + rex::path_to_utf8(base) + " (*_before_restore)");
    return false;
  }
  fs::path antes;
  if (hay_perfil) {
    const auto libre = NombreLibre(base, FechaHora() + "_before_restore");
    if (!libre) {
      avisos.push_back("restauracion de " + p.carpeta + " pendiente: no se pudo consultar " + rex::path_to_utf8(base) +
                       "; se reintenta al arrancar");
      return false;
    }
    antes = base / rex::to_path(*libre);
    std::error_code e;
    fs::rename(perfil, antes, e);
    if (e) {
      avisos.push_back("restauracion de " + p.carpeta + " pendiente: no se pudo apartar el perfil actual; se reintenta "
                       "al arrancar");
      return false;
    }
  }
  std::error_code e;
  fs::rename(preparada, perfil, e);
  if (!e) {
    avisos.push_back("restaurado " + p.carpeta + " desde " + p.copia +
                     (antes.empty() ? "" : " (el anterior queda en " + rex::path_to_utf8(antes) + ")"));
    return true;
  }
  if (antes.empty()) {
    avisos.push_back("restauracion de " + p.carpeta + " pendiente: no se pudo poner la copia preparada; se reintenta "
                     "al arrancar");
    return false;
  }
  std::error_code e3;
  fs::rename(antes, perfil, e3);
  avisos.push_back(e3 ? "restauracion de " + p.carpeta + " pendiente: no se pudo poner la copia ni devolver el perfil, "
                            "que esta en " + rex::path_to_utf8(antes) + "; se reintenta al arrancar"
                      : "restauracion de " + p.carpeta + " pendiente: no se pudo poner la copia; el perfil sigue como "
                            "estaba y se reintenta al arrancar");
  return false;
}

// ------------------------------------------------------------------------------------------------------------------
// The Saves tab (UI thread only). Its texts, in the order of the menu's languages (game_menu_text.h): en fr de it es
// pl ru pt ja ko zh-Hans zh-Hant.
// ------------------------------------------------------------------------------------------------------------------
using Textos = const char* const[blur::kMenuLanguages];
Textos kPartidas = {
    "Saves",
    "Sauvegardes",
    "Spielstände",
    "Salvataggi",
    "Partidas",
    "Zapisy",
    "Сохранения",
    "Saves",
    "セーブ",
    "저장",
    "存档",
    "存檔",
};
Textos kPerfil = {
    "Profile",
    "Profil",
    "Profil",
    "Profilo",
    "Perfil",
    "Profil",
    "Профиль",
    "Perfil",
    "プロフィール",
    "프로필",
    "档案",
    "個人檔案",
};
Textos kAyudaPerfil = {
    "The game profile whose save is copied.",
    "Le profil du jeu dont la sauvegarde est copiée.",
    "Das Spielprofil, dessen Spielstand gesichert wird.",
    "Il profilo del gioco di cui copiare il salvataggio.",
    "El perfil del juego cuya partida se copia.",
    "Profil gry, którego zapis jest kopiowany.",
    "Профиль игры, сохранение которого копируется.",
    "O perfil do jogo cujo save é copiado.",
    "セーブをコピーするゲームのプロフィールです。",
    "저장 데이터를 복사할 게임 프로필입니다.",
    "要复制存档的游戏档案。",
    "要複製存檔的遊戲個人檔案。",
};
Textos kSinPerfil = {
    "No profiles yet. Create one in the game and save first.",
    "Aucun profil. Créez-en un dans le jeu et sauvegardez d'abord.",
    "Noch keine Profile. Erstelle zuerst eines im Spiel und speichere.",
    "Nessun profilo. Creane uno nel gioco e salva prima.",
    "Aún no hay perfiles. Crea uno en el juego y guarda primero.",
    "Brak profili. Najpierw utwórz profil w grze i zapisz.",
    "Профилей пока нет. Сначала создайте профиль в игре и сохранитесь.",
    "Ainda não há perfis. Crie um no jogo e salve primeiro.",
    "プロフィールがありません。先にゲームで作成して保存してください。",
    "프로필이 없습니다. 먼저 게임에서 만들고 저장하세요.",
    "尚无档案。请先在游戏中创建并存档。",
    "尚無個人檔案。請先在遊戲中建立並存檔。",
};
Textos kCrear = {
    "Back Up Now",
    "Sauvegarder maintenant",
    "Jetzt sichern",
    "Crea copia ora",
    "Crear copia ahora",
    "Utwórz kopię",
    "Создать копию",
    "Fazer cópia agora",
    "今すぐバックアップ",
    "지금 백업",
    "立即备份",
    "立即備份",
};
Textos kAyudaCrear = {
    "Keeps a copy of this profile's save and of your achievements. Your save doesn't change.",
    "Garde une copie de la sauvegarde de ce profil et de vos succès. Votre sauvegarde ne change pas.",
    "Legt eine Kopie des Spielstands dieses Profils und deiner Erfolge an. Dein Spielstand bleibt gleich.",
    "Conserva una copia del salvataggio di questo profilo e dei tuoi obiettivi. Il salvataggio non cambia.",
    "Guarda una copia de la partida de este perfil y de tus logros. No cambia tu partida.",
    "Zachowuje kopię zapisu tego profilu i twoich osiągnięć. Twój zapis się nie zmienia.",
    "Сохраняет копию сохранения этого профиля и ваших достижений. Само сохранение не меняется.",
    "Guarda uma cópia do save deste perfil e das suas conquistas. O seu save não muda.",
    "このプロフィールのセーブと実績をコピーします。セーブ自体は変わりません。",
    "이 프로필의 저장 데이터와 도전 과제를 복사해 둡니다. 저장 데이터는 바뀌지 않습니다.",
    "保留此档案存档和成就的副本。存档本身不会改变。",
    "保留此個人檔案存檔和成就的副本。存檔本身不會改變。",
};
Textos kCopia = {
    "Backup",
    "Copie",
    "Sicherung",
    "Copia",
    "Copia",
    "Kopia",
    "Копия",
    "Cópia",
    "バックアップ",
    "백업",
    "备份",
    "備份",
};
Textos kNinguna = {
    "None",
    "Aucune",
    "Keine",
    "Nessuna",
    "Ninguna",
    "Brak",
    "Нет",
    "Nenhuma",
    "なし",
    "없음",
    "无",
    "無",
};
Textos kAyudaCopia = {
    "Choose a backup with left and right.",
    "Choisissez une copie avec gauche et droite.",
    "Wähle mit links und rechts eine Sicherung.",
    "Scegli una copia con sinistra e destra.",
    "Elige una copia con izquierda y derecha.",
    "Wybierz kopię w lewo lub w prawo.",
    "Выберите копию кнопками влево и вправо.",
    "Escolha uma cópia com esquerda e direita.",
    "左右でバックアップを選びます。",
    "왼쪽과 오른쪽으로 백업을 고르세요.",
    "用左右键选择备份。",
    "用左右鍵選擇備份。",
};
Textos kLogrosEnCopia = {
    "Achievements in this backup:",
    "Succès dans cette copie :",
    "Erfolge in dieser Sicherung:",
    "Obiettivi in questa copia:",
    "Logros en esta copia:",
    "Osiągnięcia w tej kopii:",
    "Достижения в этой копии:",
    "Conquistas nesta cópia:",
    "このバックアップの実績：",
    "이 백업의 도전 과제:",
    "此备份中的成就：",
    "此備份中的成就：",
};
Textos kAntes = {
    "before restoring",
    "avant restauration",
    "vor Wiederherstellung",
    "prima del ripristino",
    "antes de restaurar",
    "przed przywróceniem",
    "до восстановления",
    "antes de restaurar",
    "復元前",
    "복원 전",
    "还原前",
    "還原前",
};
Textos kRestaurar = {
    "Restore This Backup",
    "Restaurer cette copie",
    "Diese Sicherung laden",
    "Ripristina questa copia",
    "Restaurar esta copia",
    "Przywróć tę kopię",
    "Восстановить копию",
    "Restaurar esta cópia",
    "このバックアップを復元",
    "이 백업 복원",
    "还原此备份",
    "還原此備份",
};
Textos kAyudaRestaurar = {
    "Done when the game is opened again. The current save is kept as another backup. You don't lose any achievements.",
    "Appliqué au prochain lancement du jeu. La sauvegarde actuelle est gardée comme une autre copie. Vous ne perdez aucun succès.",
    "Geschieht beim nächsten Start des Spiels. Der aktuelle Spielstand bleibt als weitere Sicherung. Du verlierst keine Erfolge.",
    "Si applica alla prossima apertura del gioco. Il salvataggio attuale resta come altra copia. Non perdi nessun obiettivo.",
    "Se aplica al volver a abrir el juego. La partida actual se guarda como otra copia. No pierdes ningún logro.",
    "Nastąpi po ponownym uruchomieniu gry. Obecny zapis zostanie zachowany jako kolejna kopia. Nie stracisz żadnych osiągnięć.",
    "Выполняется при следующем запуске игры. Текущее сохранение останется как ещё одна копия. Достижения не теряются.",
    "Aplica-se ao abrir o jogo de novo. O save atual é guardado como outra cópia. Você não perde nenhuma conquista.",
    "次にゲームを起動したときに行われます。今のセーブは別のバックアップとして残ります。実績は失われません。",
    "게임을 다시 열 때 적용됩니다. 현재 저장 데이터는 다른 백업으로 남습니다. 도전 과제는 사라지지 않습니다.",
    "下次打开游戏时生效。当前存档会另存为一个备份。不会丢失任何成就。",
    "下次開啟遊戲時生效。目前的存檔會另存為一個備份。不會遺失任何成就。",
};
Textos kCancelar = {
    "Cancel Restore",
    "Annuler la restauration",
    "Wiederherstellung abbrechen",
    "Annulla ripristino",
    "Cancelar restauración",
    "Anuluj przywracanie",
    "Отменить восстановление",
    "Cancelar restauração",
    "復元を取り消す",
    "복원 취소",
    "取消还原",
    "取消還原",
};
Textos kAyudaCancelar = {
    "A restore is waiting for the next start of the game. Press to cancel it.",
    "Une restauration attend le prochain lancement du jeu. Appuyez pour l'annuler.",
    "Eine Wiederherstellung wartet auf den nächsten Start des Spiels. Drücken bricht sie ab.",
    "Un ripristino attende la prossima apertura del gioco. Premi per annullarlo.",
    "Hay una restauración pendiente para cuando vuelvas a abrir el juego. Pulsa para cancelarla.",
    "Przywracanie czeka na następne uruchomienie gry. Naciśnij, aby je anulować.",
    "Восстановление ждёт следующего запуска игры. Нажмите, чтобы отменить.",
    "Há uma restauração à espera da próxima abertura do jogo. Pressione para cancelar.",
    "次の起動時に復元する予定です。押すと取り消します。",
    "다음 게임 실행 때 복원할 예정입니다. 누르면 취소합니다.",
    "已安排在下次打开游戏时还原。按下可取消。",
    "已安排在下次開啟遊戲時還原。按下可取消。",
};
Textos kBorrar = {
    "Delete This Backup",
    "Supprimer cette copie",
    "Diese Sicherung löschen",
    "Elimina questa copia",
    "Borrar esta copia",
    "Usuń tę kopię",
    "Удалить копию",
    "Apagar esta cópia",
    "このバックアップを削除",
    "이 백업 삭제",
    "删除此备份",
    "刪除此備份",
};
Textos kAyudaBorrar = {
    "Deletes only the chosen backup. Your save doesn't change.",
    "Supprime seulement la copie choisie. Votre sauvegarde ne change pas.",
    "Löscht nur die gewählte Sicherung. Dein Spielstand bleibt gleich.",
    "Elimina solo la copia scelta. Il salvataggio non cambia.",
    "Borra solo la copia elegida. Tu partida no cambia.",
    "Usuwa tylko wybraną kopię. Twój zapis się nie zmienia.",
    "Удаляет только выбранную копию. Сохранение не меняется.",
    "Apaga só a cópia escolhida. O seu save não muda.",
    "選んだバックアップだけを削除します。セーブは変わりません。",
    "선택한 백업만 삭제합니다. 저장 데이터는 바뀌지 않습니다.",
    "只删除所选备份。存档不会改变。",
    "只刪除所選備份。存檔不會改變。",
};
Textos kSeguro = {
    "Sure? Press again",
    "Sûr ? Appuyez encore",
    "Sicher? Erneut drücken",
    "Sicuro? Premi ancora",
    "¿Seguro? Pulsa otra vez",
    "Na pewno? Naciśnij znów",
    "Точно? Нажмите ещё раз",
    "Certeza? Pressione de novo",
    "よろしいですか？もう一度",
    "확실합니까? 다시 누르세요",
    "确定？再按一次",
    "確定？再按一次",
};
Textos kPulsar = {
    "Press",
    "Appuyer",
    "Drücken",
    "Premi",
    "Pulsar",
    "Naciśnij",
    "Нажать",
    "Pressionar",
    "押す",
    "누르기",
    "按下",
    "按下",
};
const char* const kMensajes[][blur::kMenuLanguages] = {
    {"Backup created.",
     "Copie créée.",
     "Sicherung erstellt.",
     "Copia creata.",
     "Copia creada.",
     "Kopia utworzona.",
     "Копия создана.",
     "Cópia criada.",
     "バックアップを作成しました。",
     "백업을 만들었습니다.",
     "备份已创建。",
     "備份已建立。"},
    {"The game is using the save right now. Try again in a moment.",
     "Le jeu utilise la sauvegarde en ce moment. Réessayez dans un instant.",
     "Das Spiel benutzt den Spielstand gerade. Versuche es gleich noch einmal.",
     "Il gioco sta usando il salvataggio. Riprova tra un momento.",
     "El juego está usando la partida ahora mismo. Inténtalo de nuevo en un momento.",
     "Gra używa teraz zapisu. Spróbuj ponownie za chwilę.",
     "Игра сейчас использует сохранение. Повторите чуть позже.",
     "O jogo está usando o save agora. Tente de novo daqui a pouco.",
     "ゲームがセーブを使用中です。少し待ってからやり直してください。",
     "게임이 저장 데이터를 사용 중입니다. 잠시 후 다시 시도하세요.",
     "游戏正在使用存档。请稍后再试。",
     "遊戲正在使用存檔。請稍後再試。"},
    {"The backup could not be made. Your save has not changed.",
     "La copie n'a pas pu être faite. Votre sauvegarde n'a pas changé.",
     "Die Sicherung ist fehlgeschlagen. Dein Spielstand ist unverändert.",
     "Non è stato possibile creare la copia. Il salvataggio non è cambiato.",
     "No se ha podido crear la copia. Tu partida no ha cambiado.",
     "Nie udało się utworzyć kopii. Twój zapis się nie zmienił.",
     "Не удалось создать копию. Сохранение не изменилось.",
     "Não foi possível criar a cópia. O seu save não mudou.",
     "バックアップを作成できませんでした。セーブは変わっていません。",
     "백업을 만들지 못했습니다. 저장 데이터는 바뀌지 않았습니다.",
     "无法创建备份。存档没有改变。",
     "無法建立備份。存檔沒有改變。"},
    {"Close the game and open it again to restore this backup.",
     "Fermez le jeu et relancez-le pour restaurer cette copie.",
     "Beende das Spiel und starte es neu, um diese Sicherung zu laden.",
     "Chiudi e riapri il gioco per ripristinare questa copia.",
     "Cierra y vuelve a abrir el juego para restaurar esta copia.",
     "Zamknij grę i uruchom ją ponownie, aby przywrócić tę kopię.",
     "Закройте игру и откройте её снова, чтобы восстановить копию.",
     "Feche e abra o jogo de novo para restaurar esta cópia.",
     "ゲームを終了して起動し直すと、このバックアップが復元されます。",
     "게임을 닫고 다시 열면 이 백업이 복원됩니다.",
     "关闭并重新打开游戏即可还原此备份。",
     "關閉並重新開啟遊戲即可還原此備份。"},
    {"This backup can't be read. Nothing has changed.",
     "Cette copie est illisible. Rien n'a changé.",
     "Diese Sicherung ist nicht lesbar. Nichts wurde geändert.",
     "Questa copia non è leggibile. Non è cambiato nulla.",
     "Esta copia no se puede leer. No ha cambiado nada.",
     "Nie można odczytać tej kopii. Nic się nie zmieniło.",
     "Эта копия не читается. Ничего не изменилось.",
     "Não é possível ler esta cópia. Nada mudou.",
     "このバックアップを読み取れません。何も変わっていません。",
     "이 백업을 읽을 수 없습니다. 바뀐 것은 없습니다.",
     "无法读取此备份。没有任何改变。",
     "無法讀取此備份。沒有任何改變。"},
    {"The restore could not be prepared. Nothing has changed.",
     "La restauration n'a pas pu être préparée. Rien n'a changé.",
     "Die Wiederherstellung konnte nicht vorbereitet werden. Nichts wurde geändert.",
     "Non è stato possibile preparare il ripristino. Non è cambiato nulla.",
     "No se ha podido preparar la restauración. No ha cambiado nada.",
     "Nie udało się przygotować przywracania. Nic się nie zmieniło.",
     "Не удалось подготовить восстановление. Ничего не изменилось.",
     "Não foi possível preparar a restauração. Nada mudou.",
     "復元を準備できませんでした。何も変わっていません。",
     "복원을 준비하지 못했습니다. 바뀐 것은 없습니다.",
     "无法准备还原。没有任何改变。",
     "無法準備還原。沒有任何改變。"},
    {"A restore is being finished. Close the game and open it again first.",
     "Une restauration se termine. Fermez d'abord le jeu et relancez-le.",
     "Eine Wiederherstellung wird abgeschlossen. Starte das Spiel zuerst neu.",
     "Un ripristino è in corso. Prima chiudi e riapri il gioco.",
     "Se está terminando una restauración. Primero cierra y vuelve a abrir el juego.",
     "Trwa przywracanie. Najpierw zamknij grę i uruchom ją ponownie.",
     "Идёт восстановление. Сначала закройте игру и откройте её снова.",
     "Uma restauração está terminando. Primeiro feche e abra o jogo de novo.",
     "復元を完了しています。先にゲームを起動し直してください。",
     "복원을 마치는 중입니다. 먼저 게임을 닫고 다시 여세요.",
     "正在完成还原。请先关闭并重新打开游戏。",
     "正在完成還原。請先關閉並重新開啟遊戲。"},
    {"Restore cancelled.",
     "Restauration annulée.",
     "Wiederherstellung abgebrochen.",
     "Ripristino annullato.",
     "Restauración cancelada.",
     "Przywracanie anulowane.",
     "Восстановление отменено.",
     "Restauração cancelada.",
     "復元を取り消しました。",
     "복원을 취소했습니다.",
     "已取消还原。",
     "已取消還原。"},
    {"The restore could not be cancelled.",
     "La restauration n'a pas pu être annulée.",
     "Die Wiederherstellung konnte nicht abgebrochen werden.",
     "Non è stato possibile annullare il ripristino.",
     "No se ha podido cancelar la restauración.",
     "Nie udało się anulować przywracania.",
     "Не удалось отменить восстановление.",
     "Não foi possível cancelar a restauração.",
     "復元を取り消せませんでした。",
     "복원을 취소하지 못했습니다.",
     "无法取消还原。",
     "無法取消還原。"},
    {"Backup deleted.",
     "Copie supprimée.",
     "Sicherung gelöscht.",
     "Copia eliminata.",
     "Copia borrada.",
     "Kopia usunięta.",
     "Копия удалена.",
     "Cópia apagada.",
     "バックアップを削除しました。",
     "백업을 삭제했습니다.",
     "备份已删除。",
     "備份已刪除。"},
    {"The backup could not be deleted.",
     "La copie n'a pas pu être supprimée.",
     "Die Sicherung konnte nicht gelöscht werden.",
     "Non è stato possibile eliminare la copia.",
     "No se ha podido borrar la copia.",
     "Nie udało się usunąć kopii.",
     "Не удалось удалить копию.",
     "Não foi possível apagar a cópia.",
     "バックアップを削除できませんでした。",
     "백업을 삭제하지 못했습니다.",
     "无法删除备份。",
     "無法刪除備份。"},
    {"A restore is pending. Cancel it before deleting backups.",
     "Une restauration est en attente. Annulez-la avant de supprimer des copies.",
     "Eine Wiederherstellung steht aus. Brich sie ab, bevor du Sicherungen löschst.",
     "C'è un ripristino in attesa. Annullalo prima di eliminare copie.",
     "Hay una restauración pendiente. Cancélala antes de borrar copias.",
     "Przywracanie oczekuje. Anuluj je przed usunięciem kopii.",
     "Ожидается восстановление. Отмените его, прежде чем удалять копии.",
     "Há uma restauração pendente. Cancele-a antes de apagar cópias.",
     "復元待ちです。削除する前に取り消してください。",
     "복원이 대기 중입니다. 백업을 삭제하기 전에 취소하세요.",
     "有待处理的还原。删除备份前请先取消。",
     "有待處理的還原。刪除備份前請先取消。"},
};

struct Copia {
  std::string nombre;
  uint64_t bytes = 0;
  size_t logros = 0;
};
struct Perfil {
  std::string carpeta;
  bool tiene_partida = false;
  uint64_t bytes = 0;
  std::vector<Copia> copias;  // from the newest to the oldest
};

// The result of the last action (kMensajes, in this order; the text shows in the menu's language).
enum class Aviso {
  kNinguno = -1,
  kCreada,
  kEnUso,
  kNoCreada,
  kReabrir,
  kIlegible,
  kNoPreparada,
  kTerminando,
  kCancelada,
  kNoCancelada,
  kBorrada,
  kNoBorrada,
  kPendiente,
};

enum class Confirmar { kNada, kRestaurar, kBorrar };

struct Estado {
  fs::path saves;
  std::vector<Perfil> perfiles;
  Peticion pedida;
  Peticion aplicando;
  int elegido = 0;
  int copia = 0;  // the chosen copy of the chosen profile
  Confirmar confirmar = Confirmar::kNada;
  Aviso aviso = Aviso::kNinguno;
  bool aviso_error = false;
};

Estado& EstadoApartado() {
  static Estado estado;
  return estado;
}

void Releer(Estado& s) {
  const std::string antes = s.perfiles.empty() ? std::string() : s.perfiles[size_t(s.elegido)].carpeta;
  s.perfiles.clear();
  const auto copias = s.saves / kCarpetaCopias;
  std::set<std::string> nombres;
  std::vector<fs::directory_entry> entradas;
  if (Listar(s.saves, entradas)) {
    for (const auto& e : entradas) {
      const auto n = rex::path_to_utf8(e.path().filename());
      const auto m = Minusculas(n);
      if (!EsDirectorio(e.path()) || m == "achievements" || m == "cache" || m == "backups" ||
          AcabaEn(m, kSufijoApartada)) {
        continue;
      }
      std::error_code ec;
      if (fs::is_regular_file(e.path() / rex::to_path(NombreDeCarpeta(n)), ec)) nombres.insert(n);
    }
  }
  if (Listar(copias, entradas)) {
    for (const auto& e : entradas) {
      if (EsDirectorio(e.path())) nombres.insert(rex::path_to_utf8(e.path().filename()));
    }
  }
  for (const auto& n : nombres) {
    Perfil p;
    p.carpeta = n;
    std::error_code ec;
    p.tiene_partida = fs::is_regular_file(s.saves / rex::to_path(n) / rex::to_path(NombreDeCarpeta(n)), ec);
    if (p.tiene_partida) p.bytes = BytesDe(s.saves / rex::to_path(n));
    if (Listar(copias / rex::to_path(n), entradas)) {
      for (const auto& e : entradas) {
        const auto c = rex::path_to_utf8(e.path().filename());
        if (!EsDirectorio(e.path()) || AcabaEn(c, kSufijoTemporal) || AcabaEn(c, kSufijoRestaurando)) continue;
        const auto logros = LeerLogros(RutaLogros(copias / rex::to_path(n), c));
        p.copias.push_back({c, BytesDe(e.path()), logros ? logros->size() : 0});
      }
    }
    std::sort(p.copias.begin(), p.copias.end(), [](const Copia& a, const Copia& b) { return a.nombre > b.nombre; });
    if (p.tiene_partida || !p.copias.empty()) s.perfiles.push_back(std::move(p));
  }
  s.elegido = 0;
  for (size_t i = 0; i < s.perfiles.size(); ++i) {
    if (s.perfiles[i].carpeta == antes) s.elegido = int(i);
  }
  s.pedida = LeerPeticion(copias / kFicheroPedida);
  s.aplicando = LeerPeticion(copias / kFicheroAplicando);
}

void Mensaje(Estado& s, Aviso aviso, bool error, const std::string& detalle) {
  s.aviso = aviso;
  s.aviso_error = error;
  REXLOG_INFO("[partidas] {}{}{}", kMensajes[int(aviso)][0], detalle.empty() ? "" : " ", detalle);
}

void HacerCopia(Estado& s, const Perfil& p) {
  // With the game saving, two equal reads are not enough. With the lock held the game cannot open, create or delete a
  // save during the copy; and if it already has one open (it is reading or writing), no copy is made.
  std::unique_lock<std::mutex> cerrojo(rex::system::xam::SaveCopiesLock(), std::try_to_lock);
  if (!cerrojo.owns_lock() || rex::system::xam::OpenSaves() > 0) {
    Mensaje(s, Aviso::kEnUso, true, p.carpeta);
    return;
  }
  const auto origen = s.saves / rex::to_path(p.carpeta);
  if (!PartidaLeible(origen, p.carpeta)) {
    Mensaje(s, Aviso::kNoCreada, true, "the save file of " + p.carpeta + " cannot be read");
    return;
  }
  const auto base = s.saves / kCarpetaCopias / rex::to_path(p.carpeta);
  const auto libre = NombreLibre(base, FechaHora());
  if (!libre) {
    Mensaje(s, Aviso::kNoCreada, true, "cannot read " + rex::path_to_utf8(base));
    return;
  }
  const std::string nombre = *libre;
  const auto temporal = base / rex::to_path(nombre + std::string(kSufijoTemporal));
  std::string error;
  std::error_code e;
  if (!CopiarComprobado(origen, temporal, error) || !PartidaLeible(temporal, p.carpeta)) {
    BorrarArbol(temporal, e);
    Mensaje(s, Aviso::kNoCreada, true, error.empty() ? std::string("the copied save cannot be read") : error);
    return;
  }
  const auto logros = LogrosConseguidos();
  const auto ruta_logros = RutaLogros(base, nombre);
  if (!logros.empty() && !EscribirFichero(ruta_logros, TextoLogros(logros))) {
    BorrarArbol(temporal, e);
    fs::remove(ruta_logros, e);
    Mensaje(s, Aviso::kNoCreada, true, "cannot copy the achievements");
    return;
  }
  fs::rename(temporal, base / rex::to_path(nombre), e);
  if (e) {
    std::error_code e2;
    BorrarArbol(temporal, e2);
    fs::remove(ruta_logros, e2);
    Mensaje(s, Aviso::kNoCreada, true, "cannot rename the new backup");
    return;
  }
  s.copia = 0;  // the newest
  Mensaje(s, Aviso::kCreada, false, p.carpeta + "/" + nombre + ", " + std::to_string(logros.size()) + " achievements");
}

void PedirRestauracion(Estado& s, const Perfil& p, const Copia& c) {
  if (s.aplicando.estado != Registro::kAusente) {
    Mensaje(s, Aviso::kTerminando, true, p.carpeta);
    return;
  }
  const auto copias = s.saves / kCarpetaCopias;
  if (!PartidaLeible(copias / rex::to_path(p.carpeta) / rex::to_path(c.nombre), p.carpeta)) {
    Mensaje(s, Aviso::kIlegible, true, p.carpeta + "/" + c.nombre);
    return;
  }
  std::error_code e;
  fs::create_directories(copias, e);
  if (!EscribirSustituyendo(copias / kFicheroPedida, p.carpeta + "\n" + c.nombre + "\n")) {
    Mensaje(s, Aviso::kNoPreparada, true, "cannot write the restore request");
    return;
  }
  Mensaje(s, Aviso::kReabrir, false, p.carpeta + "/" + c.nombre);
}

void CancelarRestauracion(Estado& s) {
  std::error_code e;
  fs::remove(s.saves / kCarpetaCopias / kFicheroPedida, e);
  Mensaje(s, e ? Aviso::kNoCancelada : Aviso::kCancelada, bool(e), "");
}

void BorrarCopia(Estado& s, const Perfil& p, const Copia& c) {
  // If a restore record cannot be read, which copy is pending is not known and none is deleted.
  if (s.pedida.estado == Registro::kIlegible || s.aplicando.estado == Registro::kIlegible) {
    Mensaje(s, Aviso::kPendiente, true, "a restore request cannot be read");
    return;
  }
  for (const Peticion* r : {&s.pedida, &s.aplicando}) {
    if (r->estado == Registro::kValido && r->carpeta == p.carpeta && r->copia == c.nombre) {
      Mensaje(s, Aviso::kPendiente, true, c.nombre);
      return;
    }
  }
  std::error_code e;
  const auto base = s.saves / kCarpetaCopias / rex::to_path(p.carpeta);
  BorrarArbol(base / rex::to_path(c.nombre), e);
  if (e) {
    Mensaje(s, Aviso::kNoBorrada, true, c.nombre);
    return;
  }
  fs::remove(RutaLogros(base, c.nombre), e);
  // No empty folders for the user: the profile's goes with its last copy.
  fs::remove(base, e);
  Mensaje(s, Aviso::kBorrada, false, p.carpeta + "/" + c.nombre);
}

std::string Tamano(uint64_t bytes) {
  char texto[32];
  if (bytes >= 1024 * 1024) {
    std::snprintf(texto, sizeof(texto), "%.1f MB", double(bytes) / (1024.0 * 1024.0));
  } else {
    std::snprintf(texto, sizeof(texto), "%.0f KB", double(bytes) / 1024.0);
  }
  return texto;
}

// "2026-12-18_21-40-05" as the date and time of the menu's language; with "_before_restore", it says so after it.
std::string FechaDeCopia(const std::string& nombre, int idioma) {
  int a = 0, m = 0, d = 0, h = 0, min = 0;
  if (std::sscanf(nombre.c_str(), "%4d-%2d-%2d_%2d-%2d", &a, &m, &d, &h, &min) != 5) return nombre;
  char t[64];
  switch (idioma) {
    case 1: case 3: case 4: case 7:  // fr it es pt
      std::snprintf(t, sizeof(t), "%02d/%02d/%04d %02d:%02d", d, m, a, h, min);
      break;
    case 2: case 5: case 6:  // de pl ru
      std::snprintf(t, sizeof(t), "%02d.%02d.%04d %02d:%02d", d, m, a, h, min);
      break;
    default:
      std::snprintf(t, sizeof(t), "%04d-%02d-%02d %02d:%02d", a, m, d, h, min);
  }
  std::string texto = t;
  if (nombre.find("_before_restore") != std::string::npos) texto += std::string(" (") + kAntes[idioma] + ")";
  return texto;
}

using Fila = blur::GameMenuDialog::Setting;

Fila NuevaFila(const char* texto, std::string valor, const char* ayuda, bool boton, std::function<void(int)> accion) {
  Fila f;
  f.label = texto;
  f.key = "#partidas";
  f.value = f.running = -1;
  f.custom = std::move(valor);
  f.help = ayuda;
  f.button = boton;
  f.act = std::move(accion);
  return f;
}

// Restore and delete are pressed twice: the first asks for confirmation.
bool Confirmado(Estado& s, Confirmar que) {
  if (s.confirmar == que) {
    s.confirmar = Confirmar::kNada;
    return true;
  }
  s.confirmar = que;
  s.aviso = Aviso::kNinguno;
  return false;
}

std::string FilasPartidas(std::vector<Fila>& filas, int idioma, blur::GameMenuSavesEvent evento) {
  const int i = idioma >= 0 && idioma < blur::kMenuLanguages ? idioma : 0;
  auto& s = EstadoApartado();
  if (s.saves.empty()) return {};
  if (evento != blur::GameMenuSavesEvent::kRebuild) {  // moving clears the confirmation and the message
    s.confirmar = Confirmar::kNada;
    s.aviso = Aviso::kNinguno;
  }
  if (evento == blur::GameMenuSavesEvent::kOpened) {
    s.copia = 0;
    Releer(s);  // the SD card is only read when the menu opens and after each action
  }
  const char* const pulsar = kPulsar[i];
  if (s.perfiles.empty()) {
    filas.push_back(NuevaFila(kPerfil[i], "-", kSinPerfil[i], true, [](int) {}));
  } else {
    const Perfil& p = s.perfiles[size_t(s.elegido)];
    std::string nombre = NombreDeCarpeta(p.carpeta);
    if (p.tiene_partida) nombre += " (" + Tamano(p.bytes) + ")";
    filas.push_back(NuevaFila(kPerfil[i], std::move(nombre), kAyudaPerfil[i], s.perfiles.size() < 2, [](int paso) {
      auto& e = EstadoApartado();
      const int n = int(e.perfiles.size());
      if (n < 2) return;
      e.elegido = (e.elegido + paso + n) % n;
      e.copia = 0;
    }));
    if (p.tiene_partida) {
      filas.push_back(NuevaFila(kCrear[i], pulsar, kAyudaCrear[i], true, [](int) {
        auto& e = EstadoApartado();
        const Perfil elegido = e.perfiles[size_t(e.elegido)];
        HacerCopia(e, elegido);
        Releer(e);
      }));
    }
    const int n = int(p.copias.size());
    s.copia = std::clamp(s.copia, 0, std::max(0, n - 1));
    std::string cual = kNinguna[i];
    if (n > 0) {
      cual = FechaDeCopia(p.copias[size_t(s.copia)].nombre, i);
      if (n > 1) cual += "  " + std::to_string(s.copia + 1) + "/" + std::to_string(n);
    }
    std::string ayuda_copia = kAyudaCopia[i];
    if (n > 0) {
      ayuda_copia += std::string(" ") + kLogrosEnCopia[i] + " " + std::to_string(p.copias[size_t(s.copia)].logros);
    }
    filas.push_back(NuevaFila(kCopia[i], std::move(cual), ayuda_copia.c_str(), n < 2, [](int paso) {
      auto& e = EstadoApartado();
      const int total = int(e.perfiles[size_t(e.elegido)].copias.size());
      if (total > 1) e.copia = (e.copia + paso + total) % total;
    }));
    if (s.pedida.estado != Registro::kAusente) {
      filas.push_back(NuevaFila(
          kCancelar[i], s.pedida.estado == Registro::kValido ? FechaDeCopia(s.pedida.copia, i) : std::string(pulsar),
          kAyudaCancelar[i], true, [](int) {
            auto& e = EstadoApartado();
            CancelarRestauracion(e);
            Releer(e);
          }));
    } else if (n > 0) {
      filas.push_back(NuevaFila(kRestaurar[i], s.confirmar == Confirmar::kRestaurar ? kSeguro[i] : pulsar,
                                kAyudaRestaurar[i], true, [](int) {
                                  auto& e = EstadoApartado();
                                  if (!Confirmado(e, Confirmar::kRestaurar)) return;
                                  const Perfil elegido = e.perfiles[size_t(e.elegido)];
                                  PedirRestauracion(e, elegido, elegido.copias[size_t(e.copia)]);
                                  Releer(e);
                                }));
    }
    if (n > 0) {
      filas.push_back(NuevaFila(kBorrar[i], s.confirmar == Confirmar::kBorrar ? kSeguro[i] : pulsar, kAyudaBorrar[i],
                                true, [](int) {
                                  auto& e = EstadoApartado();
                                  if (!Confirmado(e, Confirmar::kBorrar)) return;
                                  const Perfil elegido = e.perfiles[size_t(e.elegido)];
                                  BorrarCopia(e, elegido, elegido.copias[size_t(e.copia)]);
                                  Releer(e);
                                }));
    }
  }
  // The message takes the place of the help in every row; moving to another clears it.
  if (s.aviso != Aviso::kNinguno) {
    for (Fila& f : filas) {
      f.help = kMensajes[int(s.aviso)][i];
      f.help_warn = s.aviso_error;
    }
  }
  // Only to measure the menu's footer: its height does not change when a message shows.
  for (const auto& m : kMensajes) filas[0].choice_help.push_back(m[i]);
  for (const auto* t : {&kSinPerfil, &kAyudaPerfil, &kAyudaCrear, &kAyudaCopia, &kAyudaRestaurar, &kAyudaCancelar,
                        &kAyudaBorrar}) {
    filas[0].choice_help.push_back((*t)[i]);
  }
  filas[0].choice_help.push_back(std::string(kAyudaCopia[i]) + " " + kLogrosEnCopia[i] + " 00");
  return kPartidas[i];
}

}  // namespace

void AplicarRestauracionPendiente(const fs::path& saves, std::vector<std::string>& avisos) {
  const auto copias = saves / kCarpetaCopias;
  if (!EsDirectorio(copias)) return;
  const auto ruta_pedida = copias / kFicheroPedida;
  const auto ruta_aplicando = copias / kFicheroAplicando;

  // 1. A restore that already started the change: it is only finished (never prepared or applied again).
  auto aplicando = LeerPeticion(ruta_aplicando);
  if (aplicando.estado == Registro::kIlegible) {
    avisos.push_back("restore.aplicando no se puede leer: no se toca nada de las copias");
  } else if (aplicando.estado == Registro::kValido && TerminarRestauracion(saves, aplicando, avisos) &&
             RestaurarLogros(saves, aplicando, avisos)) {
    std::error_code e;
    fs::remove(ruta_aplicando, e);
    if (e) {
      avisos.push_back("restauracion hecha, pero no se pudo quitar restore.aplicando (no se repetira)");
    }
  }

  // 2. A requested restore, if no other is half done: it is prepared, marked as "aplicando" and applied.
  aplicando = LeerPeticion(ruta_aplicando);
  const auto pedida = LeerPeticion(ruta_pedida);
  if (pedida.estado == Registro::kIlegible) {
    avisos.push_back("restore.txt no se puede leer: no se restaura nada (se puede cancelar desde el menu)");
  } else if (pedida.estado == Registro::kValido && aplicando.estado == Registro::kAusente) {
    const auto base = copias / rex::to_path(pedida.carpeta);
    const auto origen = base / rex::to_path(pedida.copia);
    const auto preparada = RutaPreparada(copias, pedida);
    auto temporal = preparada;
    temporal += std::string(kSufijoTemporal);
    std::error_code e, e2;
    BorrarArbol(temporal, e);
    BorrarArbol(preparada, e2);  // from an earlier preparation that was cut: without restore.aplicando it is not needed
    std::string error;
    if (e || e2) {
      avisos.push_back("no se restaura " + pedida.carpeta + ": no se pudieron quitar los restos de un intento anterior");
    } else if (!PartidaLeible(origen, pedida.carpeta)) {
      avisos.push_back("no se restaura " + pedida.carpeta + ": la copia " + pedida.copia +
                       " no tiene una partida que se pueda leer (se quita la peticion)");
      fs::remove(ruta_pedida, e);
    } else if (!CopiarComprobado(origen, temporal, error) || !PartidaLeible(temporal, pedida.carpeta)) {
      BorrarArbol(temporal, e);
      avisos.push_back("no se restaura " + pedida.carpeta + " (se reintenta al arrancar): " +
                       (error.empty() ? std::string("la copia preparada no se puede leer") : error));
    } else {
      fs::rename(temporal, preparada, e);
      if (e) {
        avisos.push_back("no se restaura " + pedida.carpeta + " (se reintenta al arrancar): no se pudo preparar");
      } else {
        fs::rename(ruta_pedida, ruta_aplicando, e);
        if (e) {
          avisos.push_back("no se restaura " + pedida.carpeta + " (se reintenta al arrancar): no se pudo marcar");
        } else if (TerminarRestauracion(saves, pedida, avisos) && RestaurarLogros(saves, pedida, avisos)) {
          fs::remove(ruta_aplicando, e);
          if (e) avisos.push_back("restauracion hecha, pero no se pudo quitar restore.aplicando (no se repetira)");
        }
      }
    }
  }

  // 3. Leftovers: half-made copies (.tmp) always go; prepared ones (.restaurando) only if there is no record (not
  // even an unreadable one) that may need them. No empty folders.
  const auto queda_pedida = LeerPeticion(ruta_pedida);
  const auto queda_aplicando = LeerPeticion(ruta_aplicando);
  const bool sin_registros =
      queda_pedida.estado == Registro::kAusente && queda_aplicando.estado == Registro::kAusente;
  std::vector<fs::directory_entry> perfiles, entradas;
  if (Listar(copias, perfiles)) {
    for (const auto& perfil : perfiles) {
      if (!EsDirectorio(perfil.path()) || !Listar(perfil.path(), entradas)) continue;
      for (const auto& e : entradas) {
        const auto n = rex::path_to_utf8(e.path().filename());
        if (AcabaEn(n, kSufijoTemporal) || (sin_registros && AcabaEn(n, kSufijoRestaurando))) {
          std::error_code ec;
          BorrarArbol(e.path(), ec);
          avisos.push_back((ec ? "NO se pudo quitar el resto " : "quitado el resto ") + rex::path_to_utf8(e.path()));
        }
      }
      std::error_code ec;
      fs::remove(perfil.path(), ec);  // only if it was left empty
    }
  }
  std::error_code ec;
  fs::remove(copias / (std::string(kFicheroPedida) + std::string(kSufijoTemporal)), ec);
  fs::remove(copias, ec);  // only if it was left empty
}

void RegistrarApartadoSave(const fs::path& saves) {
  EstadoApartado().saves = saves;
  blur::SetGameMenuSavesRows(FilasPartidas);
}

bool CopiarPartidas() {
  auto& s = EstadoApartado();
  if (s.saves.empty()) return false;
  Releer(s);
  int hechas = 0, fallidas = 0;
  bool en_uso = false;
  for (const Perfil& p : std::vector<Perfil>(s.perfiles)) {
    if (!p.tiene_partida) continue;
    HacerCopia(s, p);
    ++(s.aviso_error ? fallidas : hechas);
    en_uso |= s.aviso == Aviso::kEnUso;
  }
  Releer(s);
  s.aviso = Aviso::kNinguno;
  s.aviso_error = false;
  // One old profile that cannot be read does not count when another was copied.
  return !en_uso && (fallidas == 0 || hechas > 0);
}

std::string TextosDelMenu() {
  std::string textos;
  for (int i = 0; i < blur::kMenuLanguages; ++i) {
    for (const auto* t : {&kPartidas, &kPerfil, &kAyudaPerfil, &kSinPerfil, &kCrear, &kAyudaCrear, &kCopia, &kNinguna, &kAyudaCopia, &kLogrosEnCopia, &kAntes, &kRestaurar, &kAyudaRestaurar, &kCancelar, &kAyudaCancelar, &kBorrar, &kAyudaBorrar, &kSeguro, &kPulsar}) {
      textos += (*t)[i];
    }
    for (const auto& m : kMensajes) textos += m[i];
  }
  return textos;
}

}  // namespace nfsmw::copias
