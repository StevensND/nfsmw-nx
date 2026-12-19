// nfsmw - new version notice and update from the console. The download does the same as the web installer's
// nfsmw-nx-update.zip, with the files put on the SD card.
//
//   - When the game reaches the menus (not in the intro), a thread on core 3 asks the GitHub API for the latest
//     published version. Without a network, without an answer or with nothing new, nothing is shown.
//   - The notice only shows in the menus. L + R + Down opens the card; nothing is downloaded until "Update" is pressed.
//   - The program is downloaded to a separate file and is only used if its SHA-256 is the one GitHub publishes. Until
//     then the installed one is not touched. Then: installed -> .old, new -> installed (two renames). The .old is
//     deleted when the new version reaches the menus.
//   - nfsmw.toml: the new version's, with what the player had changed (MezclarToml). The previous one, in .old.
//   - Saves, music and game_root are not touched.
//
// A published version needs two files: nfsmw-nx.nro and nfsmw.toml. The news come in the release text, in a comment
// GitHub does not show:
//   <!-- nfsmw-nx-news
//   {"en": ["..."], "es": ["..."]}
//   -->
// Without it, the first lines of the text that start with a dash.
//   - The game's shaders are not in the NRO: the web installer makes them from the player's disc (deko3d_glsl.bin). A
//     version that changes them says so in that same comment with "shaders": N, and then the card downloads nothing and
//     sends the player to the web installer. When the shaders change, raise kShaders and put it in the notes.
#include "nfsmw_actualizacion.h"

#include "../game_menu.h"
#include "../game_menu_text.h"
#include "nfsmw_cuadro.h"
#include "nfsmw_musica_mega.h"
#include "nfsmw_musica_propia.h"

#include "nfsmw_toml_de_serie.h"  // kTomlDeSerie (made by CMake from dist/switch/nfsmw-nx/nfsmw.toml)

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>
#include <vector>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/ui/imgui_dialog.h>

#ifdef __SWITCH__
#include "renut_engine/gpu/banjo_renut_deko3d.h"
#include <curl/curl.h>
#include <switch.h>
#include <sys/statvfs.h>
#endif

#ifndef NFSMW_VERSION
#define NFSMW_VERSION "0.0.0"
#endif

REXCVAR_DEFINE_BOOL(nfsmw_actualizacion, true, "NFSMW", "Looks for a new version when the game reaches its menus");
REXCVAR_DEFINE_STRING(nfsmw_actualizacion_omitir, "", "NFSMW",
                      "The version whose notice is not shown (\"Don't notify me about this version\")");
REXCVAR_DEFINE_STRING(nfsmw_actualizacion_url, "https://api.github.com/repos/StevensND/nfsmw-nx/releases/latest", "NFSMW",
                      "Where the latest version is read from (GitHub's releases API)");

namespace nfsmw::actualizacion {
namespace {

namespace fs = std::filesystem;

// ---- Texts: en fr de it es pl ru pt ja ko zh-Hans zh-Hant (game_menu_text.h) ----
enum {
  T_HAY, T_TIENES, T_PULSA, T_NOVEDADES, T_DESCARGA, T_OMITIR, T_AHORA_NO, T_ACTUALIZAR, T_BAJANDO, T_CANCELAR,
  T_LISTA, T_CIERRA, T_SEGUIR, T_CERRAR, T_FALLO, T_FALLO_AYUDA, T_REINTENTAR, T_VOLVER, T_WEB, T_CUANTOS
};
const char* const kTextos[T_CUANTOS][blur::kMenuLanguages] = {
    {"A new version is available: %s", "Une nouvelle version est disponible : %s", "Eine neue Version ist verfügbar: %s",
     "È disponibile una nuova versione: %s", "Hay una nueva versión disponible: %s", "Dostępna jest nowa wersja: %s",
     "Доступна новая версия: %s", "Há uma nova versão disponível: %s", "新しいバージョンがあります: %s",
     "새 버전이 있습니다: %s", "有新版本可用：%s", "有新版本可用：%s"},
    {"You have version %s.", "Vous avez la version %s.", "Du hast Version %s.", "Hai la versione %s.",
     "Tienes la versión %s.", "Masz wersję %s.", "У вас версия %s.", "Você tem a versão %s.",
     "現在のバージョンは %s です。", "현재 버전은 %s입니다.", "您当前的版本是 %s。", "您目前的版本是 %s。"},
    {"Press L + R + Down to update", "Appuyez sur L + R + Bas pour mettre à jour",
     "Drücke L + R + Unten zum Aktualisieren", "Premi L + R + Giù per aggiornare", "Pulsa L + R + Abajo para actualizar",
     "Naciśnij L + R + W dół, aby zaktualizować", "Нажмите L + R + Вниз, чтобы обновить",
     "Pressione L + R + Baixo para atualizar", "L + R + 下を押して更新", "L + R + 아래를 눌러 업데이트",
     "按 L + R + 下 更新", "按 L + R + 下 更新"},
    {"What's new", "Nouveautés", "Neuerungen", "Novità", "Novedades", "Co nowego", "Что нового", "Novidades", "新機能",
     "새로운 기능", "新内容", "新內容"},
    {"Download: %d MB. Your saves, settings and songs are kept.",
     "Téléchargement : %d Mo. Vos sauvegardes, réglages et chansons sont conservés.",
     "Download: %d MB. Deine Spielstände, Einstellungen und Lieder bleiben erhalten.",
     "Download: %d MB. Salvataggi, impostazioni e canzoni vengono mantenuti.",
     "Descarga: %d MB. Tus partidas, ajustes y canciones se conservan.",
     "Pobieranie: %d MB. Zapisy, ustawienia i utwory zostaną zachowane.",
     "Загрузка: %d МБ. Сохранения, настройки и песни останутся.",
     "Download: %d MB. Seus saves, ajustes e músicas são mantidos.",
     "ダウンロード: %d MB。セーブデータ、設定、曲はそのまま残ります。",
     "다운로드: %d MB. 저장 데이터, 설정, 노래는 그대로 유지됩니다.", "下载：%d MB。您的存档、设置和歌曲都会保留。",
     "下載：%d MB。您的存檔、設定和歌曲都會保留。"},
    {"Don't notify me about this version", "Ne plus signaler cette version", "Für diese Version nicht mehr melden",
     "Non avvisare per questa versione", "No avisar de esta versión", "Nie powiadamiaj o tej wersji",
     "Не сообщать об этой версии", "Não avisar sobre esta versão", "このバージョンは通知しない",
     "이 버전은 알리지 않기", "不再提示此版本", "不再提示此版本"},
    {"Not now", "Pas maintenant", "Nicht jetzt", "Non ora", "Ahora no", "Nie teraz", "Не сейчас", "Agora não",
     "今はしない", "나중에", "以后再说", "以後再說"},
    {"Update", "Mettre à jour", "Aktualisieren", "Aggiorna", "Actualizar", "Aktualizuj", "Обновить", "Atualizar", "更新",
     "업데이트", "更新", "更新"},
    {"Downloading version %s", "Téléchargement de la version %s", "Version %s wird heruntergeladen",
     "Download della versione %s", "Descargando la versión %s", "Pobieranie wersji %s", "Загрузка версии %s",
     "Baixando a versão %s", "バージョン %s をダウンロード中", "버전 %s 다운로드 중", "正在下载版本 %s",
     "正在下載版本 %s"},
    {"Cancel", "Annuler", "Abbrechen", "Annulla", "Cancelar", "Anuluj", "Отмена", "Cancelar", "キャンセル", "취소",
     "取消", "取消"},
    {"Version %s is ready", "La version %s est prête", "Version %s ist bereit", "La versione %s è pronta",
     "La versión %s está lista", "Wersja %s jest gotowa", "Версия %s готова", "A versão %s está pronta",
     "バージョン %s の準備ができました", "버전 %s 준비 완료", "版本 %s 已就绪", "版本 %s 已就緒"},
    {"Close the game and open it again to finish updating.", "Fermez le jeu et rouvrez-le pour terminer la mise à jour.",
     "Schließe das Spiel und öffne es erneut, um die Aktualisierung abzuschließen.",
     "Chiudi il gioco e riaprilo per completare l'aggiornamento.",
     "Cierra y vuelve a abrir el juego para terminar de actualizar.",
     "Zamknij grę i otwórz ją ponownie, aby dokończyć aktualizację.",
     "Закройте игру и откройте её снова, чтобы завершить обновление.",
     "Feche o jogo e abra-o novamente para concluir a atualização.",
     "ゲームを終了してもう一度起動すると、更新が完了します。", "게임을 종료하고 다시 실행하면 업데이트가 완료됩니다.",
     "关闭并重新打开游戏即可完成更新。", "關閉並重新開啟遊戲即可完成更新。"},
    {"Keep playing", "Continuer à jouer", "Weiterspielen", "Continua a giocare", "Seguir jugando", "Graj dalej",
     "Продолжить игру", "Continuar jogando", "ゲームを続ける", "계속 플레이", "继续游戏", "繼續遊戲"},
    {"Close the game", "Fermer le jeu", "Spiel schließen", "Chiudi il gioco", "Cerrar el juego", "Zamknij grę",
     "Закрыть игру", "Fechar o jogo", "ゲームを終了", "게임 종료", "关闭游戏", "關閉遊戲"},
    {"The update could not be completed", "La mise à jour n'a pas pu être effectuée",
     "Die Aktualisierung ist fehlgeschlagen", "Impossibile completare l'aggiornamento", "No se ha podido actualizar",
     "Nie udało się zaktualizować", "Не удалось обновить", "Não foi possível atualizar", "更新できませんでした",
     "업데이트하지 못했습니다", "更新失败", "更新失敗"},
    {"Your version has not been changed. Check the connection and the free space on the SD card.",
     "Votre version n'a pas été modifiée. Vérifiez la connexion et l'espace libre de la carte SD.",
     "Deine Version wurde nicht verändert. Prüfe die Verbindung und den freien Speicher der SD-Karte.",
     "La tua versione non è stata modificata. Controlla la connessione e lo spazio libero sulla scheda SD.",
     "Tu versión sigue igual que antes. Comprueba la conexión y el espacio libre de la tarjeta SD.",
     "Twoja wersja nie została zmieniona. Sprawdź połączenie i wolne miejsce na karcie SD.",
     "Ваша версия не изменилась. Проверьте соединение и свободное место на карте SD.",
     "Sua versão não foi alterada. Verifique a conexão e o espaço livre do cartão SD.",
     "現在のバージョンは変更されていません。接続と SD カードの空き容量を確認してください。",
     "현재 버전은 그대로입니다. 연결 상태와 SD 카드의 남은 공간을 확인하세요.",
     "您的版本没有改变。请检查网络连接和 SD 卡的剩余空间。", "您的版本沒有改變。請檢查網路連線和 SD 卡的剩餘空間。"},
    {"Try again", "Réessayer", "Erneut versuchen", "Riprova", "Reintentar", "Spróbuj ponownie", "Повторить",
     "Tentar novamente", "再試行", "다시 시도", "重试", "重試"},
    {"Back", "Retour", "Zurück", "Indietro", "Volver", "Wróć", "Назад", "Voltar", "戻る", "뒤로", "返回", "返回"},
    {"This version needs new shader files. Update it with the web installer: %s",
     "Cette version nécessite de nouveaux fichiers de shaders. Mettez-la à jour avec l'installateur web : %s",
     "Diese Version braucht neue Shader-Dateien. Aktualisiere sie mit dem Web-Installer: %s",
     "Questa versione richiede nuovi file degli shader. Aggiornala con l'installer web: %s",
     "Esta versión necesita archivos de shaders nuevos. Actualízala con el instalador web: %s",
     "Ta wersja wymaga nowych plików shaderów. Zaktualizuj ją instalatorem internetowym: %s",
     "Этой версии нужны новые файлы шейдеров. Обновите её через веб-установщик: %s",
     "Esta versão precisa de novos arquivos de shaders. Atualize-a com o instalador web: %s",
     "このバージョンには新しいシェーダーファイルが必要です。Web インストーラーで更新してください: %s",
     "이 버전에는 새 셰이더 파일이 필요합니다. 웹 설치 프로그램으로 업데이트하세요: %s",
     "此版本需要新的着色器文件。请使用网页安装程序更新：%s", "此版本需要新的著色器檔案。請使用網頁安裝程式更新：%s"},
};
const char* const kCodigos[blur::kMenuLanguages] = {"en", "fr", "de", "it", "es", "pl",
                                                   "ru", "pt", "ja", "ko", "zh-Hans", "zh-Hant"};

// The shaders (deko3d_glsl.bin) this version reads. Raise it when they change, and put it in the release notes.
constexpr int kShaders = 1;
constexpr const char* kWeb = "stevensnd.github.io/nfsmw-nx-installer";

template <typename V>
std::string Con(const char* formato, V valor) {
  char b[512];
  std::snprintf(b, sizeof(b), formato, valor);
  return b;
}

// ---- What the thread and the window share ----
enum class Fase { kNada, kHay, kBajando, kLista, kFallo };
struct Publicada {
  std::string version, nro_url, nro_sha, toml_url, toml_sha;
  uint64_t nro_bytes = 0, toml_bytes = 0;
  int shaders = kShaders;
  std::vector<std::string> novedades[blur::kMenuLanguages];
};
std::mutex g_mutex;  // g_publicada (it does not change after kHay) and the request
std::condition_variable g_cambio;
Publicada g_publicada;
bool g_pedida = false;
std::atomic<Fase> g_fase{Fase::kNada};
std::atomic<uint64_t> g_bajados{0};
std::atomic<bool> g_cancelar{false};
std::atomic<bool> g_abrir{false};  // L + R + Abajo
std::atomic<bool> g_omitida{false};
fs::path g_config;

#ifdef __SWITCH__
std::thread g_hilo;  // persistent: on the Switch a detached thread closes the game

constexpr uint64_t kMaximoNro = 300ull << 20;

std::string Hex(const uint8_t* d, size_t n) {
  std::string s;
  char b[3];
  for (size_t i = 0; i < n; ++i) {
    std::snprintf(b, sizeof(b), "%02x", d[i]);
    s += b;
  }
  return s;
}

struct Destino {
  FILE* fichero = nullptr;
  std::string* texto = nullptr;
  Sha256Context sha{};
  uint64_t bytes = 0, maximo = 0;
  bool cuenta = false, lleno = false;
};

size_t Recibir(char* p, size_t tam, size_t n, void* u) {
  auto& d = *static_cast<Destino*>(u);
  const size_t t = tam * n;
  if (d.bytes + t > d.maximo) return 0;
  if (d.texto) d.texto->append(p, t);
  if (d.fichero && std::fwrite(p, 1, t, d.fichero) != t) {
    d.lleno = true;
    return 0;
  }
  sha256ContextUpdate(&d.sha, p, t);
  d.bytes += t;
  if (d.cuenta) g_bajados.store(d.bytes, std::memory_order_relaxed);
  return t;
}

int Progreso(void*, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  return g_cancelar.load(std::memory_order_relaxed) ? 1 : 0;
}

bool Pedir(const std::string& url, Destino& d, long espera_total_s, std::string& error) {
  if (!url.empty() && url[0] == '/') {  // a file on the SD card: only to test without a published version
    sha256ContextCreate(&d.sha);
    FILE* f = std::fopen(url.c_str(), "rb");
    if (!f) {
      error = "no se puede abrir " + url;
      return false;
    }
    std::vector<char> b(256 * 1024);
    bool bien = true;
    for (size_t n; bien && (n = std::fread(b.data(), 1, b.size(), f)) > 0;)
      bien = !g_cancelar.load(std::memory_order_relaxed) && Recibir(b.data(), 1, n, &d) == n;
    std::fclose(f);
    if (!bien) error = "lectura cortada";
    return bien;
  }
  if (!nfsmw::mega::IniciarRed(error)) return false;
  CURL* c = curl_easy_init();
  if (!c) {
    error = "curl no arranca";
    return false;
  }
  sha256ContextCreate(&d.sha);
  curl_easy_setopt(c, CURLOPT_URL, url.c_str());
  curl_easy_setopt(c, CURLOPT_USERAGENT, "nfsmw-nx");
  curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
  curl_easy_setopt(c, CURLOPT_PROTOCOLS, long(CURLPROTO_HTTP | CURLPROTO_HTTPS));
  if (url.rfind("https://", 0) == 0) curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS, long(CURLPROTO_HTTPS));
  curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
  if (espera_total_s) curl_easy_setopt(c, CURLOPT_TIMEOUT, espera_total_s);
  curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1024L);  // less than 1 KB/s for 30 s: cut
  curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, Recibir);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &d);
  curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, Progreso);
  const CURLcode r = curl_easy_perform(c);
  long codigo = 0;
  curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &codigo);
  curl_easy_cleanup(c);
  if (r != CURLE_OK) {
    error = d.lleno ? "no se puede escribir en la SD"
                    : std::string(curl_easy_strerror(r)) + " (codigo " + std::to_string(codigo) + ")";
    return false;
  }
  return true;
}

std::string Sha(Sha256Context& s) {
  uint8_t h[SHA256_HASH_SIZE];
  sha256ContextGetHash(&s, h);
  return Hex(h, sizeof(h));
}

// ---- The published version ----
std::string SinMarcas(std::string s) {
  for (const char* m : {"**", "`"})
    for (size_t p; (p = s.find(m)) != std::string::npos;) s.erase(p, std::strlen(m));
  for (size_t a = 0; (a = s.find('[', a)) != std::string::npos;) {  // [text](link) -> text
    const size_t b = s.find("](", a), c = b == std::string::npos ? b : s.find(')', b);
    if (c == std::string::npos) break;
    s = s.substr(0, a) + s.substr(a + 1, b - a - 1) + s.substr(c + 1);
  }
  return s;
}

void LeerNovedades(const std::string& texto, Publicada& p) {
  constexpr const char* kMarca = "<!-- nfsmw-nx-news";
  constexpr size_t kMaximo = 6;
  const size_t a = texto.find(kMarca);
  if (a != std::string::npos) {
    const size_t b = a + std::strlen(kMarca), c = texto.find("-->", b);
    const auto j = nlohmann::json::parse(texto.substr(b, c == std::string::npos ? c : c - b), nullptr, false);
    if (j.is_object()) {
      if (const auto s = j.find("shaders"); s != j.end() && s->is_number_integer()) p.shaders = s->get<int>();
      for (int i = 0; i < blur::kMenuLanguages; ++i) {
        const auto it = j.find(kCodigos[i]);
        if (it == j.end() || !it->is_array()) continue;
        for (const auto& n : *it)
          if (n.is_string() && p.novedades[i].size() < kMaximo) p.novedades[i].push_back(n.get<std::string>());
      }
      if (!p.novedades[0].empty()) return;
    }
  }
  size_t ini = 0;
  while (ini < texto.size() && p.novedades[0].size() < kMaximo) {
    size_t fin = texto.find('\n', ini);
    if (fin == std::string::npos) fin = texto.size();
    std::string l = texto.substr(ini, fin - ini);
    ini = fin + 1;
    while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
    if (l.rfind("- ", 0) == 0 || l.rfind("* ", 0) == 0) p.novedades[0].push_back(SinMarcas(l.substr(2)));
  }
}

bool LeerPublicada(const std::string& json, Publicada& p, std::string& error) {
  const auto j = nlohmann::json::parse(json, nullptr, false);
  if (!j.is_object()) {
    error = "la respuesta no es la de una version";
    return false;
  }
  auto texto = [](const nlohmann::json& o, const char* k) {
    const auto it = o.find(k);
    return it != o.end() && it->is_string() ? it->get<std::string>() : std::string();
  };
  p = Publicada{};
  p.version = texto(j, "tag_name");
  if (!p.version.empty() && (p.version[0] == 'v' || p.version[0] == 'V')) p.version.erase(0, 1);
  const auto assets = j.find("assets");
  if (assets != j.end() && assets->is_array()) {
    for (const auto& a : *assets) {
      if (!a.is_object()) continue;
      const std::string nombre = texto(a, "name"), sha = texto(a, "digest"), url = texto(a, "browser_download_url");
      const auto tam = a.find("size");
      const uint64_t bytes = tam != a.end() && tam->is_number_unsigned() ? tam->get<uint64_t>() : 0;
      if (sha.rfind("sha256:", 0) != 0 || sha.size() != 7 + 64 || url.empty() || !bytes) continue;
      if (nombre == "nfsmw-nx.nro") p.nro_url = url, p.nro_sha = sha.substr(7), p.nro_bytes = bytes;
      if (nombre == "nfsmw.toml") p.toml_url = url, p.toml_sha = sha.substr(7), p.toml_bytes = bytes;
    }
  }
  LeerNovedades(texto(j, "body"), p);
  return true;
}

// ---- The files ----
fs::path Mas(const fs::path& p, const char* sufijo) { return fs::path(p.string() + sufijo); }

bool Escribir(const fs::path& p, const std::string& texto) {
  FILE* f = std::fopen(p.c_str(), "wb");
  if (!f) return false;
  const bool bien = std::fwrite(texto.data(), 1, texto.size(), f) == texto.size();
  return std::fclose(f) == 0 && bien;
}

std::string LeerFichero(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return in ? std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()) : std::string();
}

// new -> current, with the current one kept in .old. If the second rename fails, the first is undone.
bool Cambiar(const fs::path& actual, const fs::path& nuevo, std::string& error) {
  std::error_code ec;
  const fs::path viejo = Mas(actual, ".old");
  const bool habia = fs::exists(actual, ec);
  if (habia) {
    fs::remove(viejo, ec);
    fs::rename(actual, viejo, ec);
    if (ec) {
      error = "no se puede apartar " + actual.filename().string() + ": " + ec.message();
      return false;
    }
  }
  fs::rename(nuevo, actual, ec);
  if (!ec) return true;
  error = "no se puede poner " + actual.filename().string() + ": " + ec.message();
  if (habia) {
    std::error_code ec2;
    fs::rename(viejo, actual, ec2);
  }
  return false;
}

// What was written to the SD card (not only what was received) is the published program.
bool Comprobar(const fs::path& p, const std::string& sha) {
  FILE* f = std::fopen(p.c_str(), "rb");
  if (!f) return false;
  std::vector<uint8_t> b(1 << 20);
  Sha256Context s;
  sha256ContextCreate(&s);
  char magia[4] = {};
  bool primero = true;
  for (size_t n; (n = std::fread(b.data(), 1, b.size(), f)) > 0; primero = false) {
    if (primero && n >= 20) std::memcpy(magia, b.data() + 16, 4);
    sha256ContextUpdate(&s, b.data(), n);
  }
  std::fclose(f);
  return Sha(s) == sha && std::memcmp(magia, "NRO0", 4) == 0;
}

bool BajarPrograma(const Publicada& p, const fs::path& nuevo, std::string& error) {
  Destino d;
  d.fichero = std::fopen(nuevo.c_str(), "wb");
  if (!d.fichero) {
    error = "no se puede escribir en la SD";
    return false;
  }
  std::vector<char> bufer(512 * 1024);
  std::setvbuf(d.fichero, bufer.data(), _IOFBF, bufer.size());
  d.maximo = p.nro_bytes;
  d.cuenta = true;
  const bool bajado = Pedir(p.nro_url, d, 0, error);
  const bool cerrado = std::fclose(d.fichero) == 0;
  if (!bajado) return false;
  if (!cerrado) {
    error = "no se puede escribir en la SD";
    return false;
  }
  if (d.bytes != p.nro_bytes || Sha(d.sha) != p.nro_sha) {
    error = "el programa no coincide con el publicado (" + std::to_string(d.bytes) + " bytes)";
    return false;
  }
  if (!Comprobar(nuevo, p.nro_sha)) {
    error = "lo escrito en la SD no es el programa publicado";
    return false;
  }
  if (g_cancelar.load(std::memory_order_relaxed)) {
    error = "cancelada";
    return false;
  }
  return true;
}

bool Actualizar(const Publicada& p, std::string& error) {
  const fs::path nro = rex::filesystem::GetExecutablePath();
  const fs::path nuevo = Mas(nro, ".new");
  std::error_code ec;
  if (nro.empty() || !fs::exists(nro, ec)) {
    error = "no se sabe donde esta el programa";
    return false;
  }
  struct statvfs sd {};
  if (statvfs("sdmc:/", &sd) == 0 && uint64_t(sd.f_bavail) * sd.f_frsize < p.nro_bytes + (16ull << 20)) {
    error = "no hay sitio en la SD";
    return false;
  }
  // The toml first: it is a few KB and, if it fails, nothing big has been downloaded.
  std::string toml;
  if (!p.toml_url.empty()) {
    Destino d;
    d.texto = &toml;
    d.maximo = 256 * 1024;
    if (!Pedir(p.toml_url, d, 30, error)) return false;
    if (Sha(d.sha) != p.toml_sha) {
      error = "nfsmw.toml no coincide con el publicado";
      return false;
    }
  }
  if (!BajarPrograma(p, nuevo, error) || !Cambiar(nro, nuevo, error)) {
    fs::remove(nuevo, ec);
    return false;
  }
  REXLOG_INFO("[actualizacion] {} puesto ({} bytes, {}); el de antes, en .old", nro.string(), p.nro_bytes, p.nro_sha);
  if (!toml.empty()) {
    const std::string mio = LeerFichero(g_config);
    const fs::path nuevo_toml = Mas(g_config, ".new");
    std::string e = "no se puede escribir";
    if (Escribir(nuevo_toml, MezclarToml(toml, mio, kTomlDeSerie)) && Cambiar(g_config, nuevo_toml, e)) {
      REXLOG_INFO("[actualizacion] {} puesto con los cambios del jugador", g_config.string());
    } else {  // the old one works for the new version: what it lacks takes its factory value
      REXLOG_WARN("[actualizacion] {} se queda como estaba: {}", g_config.string(), e);
    }
  }
  return true;
}

void Hilo() {
  // Like the music thread: below the game's threads and on the system's core.
  svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3E);
  svcSetThreadCoreMask(CUR_THREAD_HANDLE, 3, 1u << 3);
  while (!nfsmw::musica_propia::EnMenus()) std::this_thread::sleep_for(std::chrono::seconds(1));
  // The running version reached the menus: the previous one (and what an unfinished download left) is no longer
  // needed.
  const fs::path nro = rex::filesystem::GetExecutablePath();
  for (const fs::path& f : {Mas(nro, ".old"), Mas(nro, ".new"), Mas(g_config, ".new")}) {
    std::error_code ec;
    if (fs::remove(f, ec)) REXLOG_INFO("[actualizacion] quitado {}", f.string());
  }
  Publicada p;
  std::string error, json;
  for (int intento = 0;; ++intento) {
    Destino d;
    json.clear();
    d.texto = &json;
    d.maximo = 1 << 20;
    if (Pedir(REXCVAR_GET(nfsmw_actualizacion_url), d, 15, error) && LeerPublicada(json, p, error)) break;
    REXLOG_INFO("[actualizacion] no se puede preguntar por la ultima version: {}", error);
    if (intento >= 1) return;  // no network: at the next start
    std::this_thread::sleep_for(std::chrono::seconds(20));
  }
  const bool nueva = VersionPosterior(p.version, NFSMW_VERSION);
  const bool vale = !p.nro_url.empty() && p.nro_bytes <= kMaximoNro;
  REXLOG_INFO("[actualizacion] instalada {}, publicada {}: {}", NFSMW_VERSION, p.version,
              !nueva  ? "al dia"
              : !vale ? "nueva, pero sin un nfsmw-nx.nro que se pueda comprobar"
                      : "nueva");
  if (!nueva || !vale) return;
  g_omitida.store(REXCVAR_GET(nfsmw_actualizacion_omitir) == p.version, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> l(g_mutex);
    g_publicada = p;
  }
  g_fase.store(Fase::kHay, std::memory_order_release);
  for (;;) {
    {
      std::unique_lock<std::mutex> l(g_mutex);
      g_cambio.wait(l, [] { return g_pedida; });
      g_pedida = false;
    }
    if (p.shaders != kShaders) continue;  // the card does not offer it
    REXLOG_INFO("[actualizacion] descargando la {} ({} bytes)", p.version, p.nro_bytes);
    error.clear();
    if (Actualizar(p, error)) {
      g_fase.store(Fase::kLista, std::memory_order_release);
      return;
    }
    const bool cancelada = g_cancelar.load(std::memory_order_relaxed);
    REXLOG_INFO("[actualizacion] {}: {}", cancelada ? "cancelada" : "fallo", error);
    g_fase.store(cancelada ? Fase::kHay : Fase::kFallo, std::memory_order_release);
  }
}
#endif  // __SWITCH__

void Omitir(const std::string& version) {  // "Do not tell me about this version", kept in the toml too
  g_omitida.store(true, std::memory_order_relaxed);
  rex::cvar::SetFlagByName("nfsmw_actualizacion_omitir", version);
  const bool bien = blur::GameMenuWriteKey(g_config, "nfsmw_actualizacion_omitir", "\"" + version + "\"");
  REXLOG_INFO("[actualizacion] no avisar de la {}{}", version, bien ? "" : " (no se puede escribir el toml)");
}

void PedirDescarga() {
  g_cancelar.store(false, std::memory_order_relaxed);
  g_bajados.store(0, std::memory_order_relaxed);
  g_fase.store(Fase::kBajando, std::memory_order_release);
  {
    std::lock_guard<std::mutex> l(g_mutex);
    g_pedida = true;
  }
  g_cambio.notify_one();
}

// ---- The window ----
class Dialogo final : public Cuadro {
 public:
  Dialogo(rex::ui::ImGuiDrawer* d, std::function<int()> idioma, std::function<void()> cerrar)
      : Cuadro(d, std::move(idioma)), cerrar_(std::move(cerrar)) {}

  bool WantsFrame() const override {
    return abierto_ || g_abrir.load(std::memory_order_relaxed) || AvisoVisible();
  }

 protected:
  void OnDraw(ImGuiIO& io) override {
    if (g_abrir.exchange(false, std::memory_order_acq_rel) && !abierto_ &&
        g_fase.load(std::memory_order_acquire) != Fase::kNada && nfsmw::musica_propia::EnMenus() &&
        !rex::ui::GameInputBlocked()) {
      abierto_ = true;
      cerrando_ = soltado_ = false;
      rex::ui::SetGameInputBlocked(true);
      REXLOG_INFO("[actualizacion] ficha abierta");
    }
    if (!abierto_) {
      if (AvisoVisible()) Aviso(io);
      return;
    }
    rex::ui::NoteGameInputBlockDrawn();
    if (cerrando_) {  // the game gets the controller back when no button is held
      if (!AlgunBoton()) {
        rex::ui::SetGameInputBlocked(false);
        abierto_ = cerrando_ = false;
      }
      return;
    }
    if (!soltado_ && !AlgunBoton()) soltado_ = true;
    Ficha(io);
  }

 private:
  static constexpr double kAvisoSegundos = 20.0;

  bool AvisoVisible() const {
    return !aviso_visto_ && !abierto_ && g_fase.load(std::memory_order_acquire) == Fase::kHay &&
           !g_omitida.load(std::memory_order_relaxed) && nfsmw::musica_propia::EnMenus() && !rex::ui::GameInputBlocked();
  }

  const char* T(int i) const { return kTextos[i][fila_]; }

  void Aviso(ImGuiIO& io) {
    const double ahora = ImGui::GetTime();
    if (aviso_desde_ < 0) {
      aviso_desde_ = ahora;
      REXLOG_INFO("[actualizacion] aviso en pantalla");
    }
    if (ahora - aviso_desde_ > kAvisoSegundos) {
      aviso_visto_ = true;
      return;
    }
    std::string version;
    {
      std::lock_guard<std::mutex> l(g_mutex);
      version = g_publicada.version;
    }
    const float m = io.DisplaySize.y * 0.04f;
    if (Abrir(io, "##nfsmw_aviso_version", ImVec2(io.DisplaySize.x - m, m), ImVec2(1, 0), 0)) {
      ImGui::PushStyleColor(ImGuiCol_Text, estilo_.accent);
      ImGui::TextUnformatted(Con(T(T_HAY), version.c_str()).c_str());
      ImGui::PopStyleColor();
      ImGui::TextUnformatted(Con(T(T_TIENES), NFSMW_VERSION).c_str());
      Hueco(0.2f);
      ImGui::TextUnformatted(T(T_PULSA));
    }
    Cerrar();
  }

  // The news in the menu's language, or in English if there are none or the font lacks a character (the Japanese,
  // Korean and Chinese one only has those the menu uses).
  const std::vector<std::string>& Novedades(const Publicada& p) const {
    const auto& n = p.novedades[fila_];
    if (fila_ == 0 || n.empty()) return p.novedades[0];
    ImFontBaked* letra = ImGui::GetFontBaked();
    for (const std::string& l : n) {
      for (const char* s = l.c_str(); *s;) {
        const unsigned char c = static_cast<unsigned char>(*s);
        const int k = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        unsigned u = k == 1 ? c : c & (0xFFu >> (k + 1));
        for (int i = 1; i < k; ++i) {
          if (!s[i]) return p.novedades[0];
          u = (u << 6) | (static_cast<unsigned char>(s[i]) & 0x3Fu);
        }
        if (u > 0xFFFF || !letra->FindGlyphNoFallback(ImWchar(u))) return p.novedades[0];
        s += k;
      }
    }
    return n;
  }

  void Ficha(ImGuiIO& io) {
    const Fase fase = g_fase.load(std::memory_order_acquire);
    if (fase != fase_vista_) {
      fase_vista_ = fase;
      soltado_ = false;  // one screen's button is not valid for the next
      std::lock_guard<std::mutex> l(g_mutex);
      p_ = g_publicada;
    }
    const Publicada& p = p_;
    // Accept and back follow the layout, as in the menu (game_menu.cpp). On the Switch the right button is A and the
    // bottom one B (switch_imgui_input.h): by letter A accepts; with the Xbox layout, by position, B accepts.
    const bool por_letra = io.ConfigNavSwapGamepadButtons;
    const ImGuiKey si = por_letra ? ImGuiKey_GamepadFaceRight : ImGuiKey_GamepadFaceDown;
    const ImGuiKey no = por_letra ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight;
    const char* const letra_si = por_letra ? "A" : "B";
    const char* const letra_no = por_letra ? "B" : "A";
    bool fuera = false;
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 110));
    if (Abrir(io, "##nfsmw_ficha_version", ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImVec2(0.5f, 0.5f),
              0.64f)) {
      if (fase == Fase::kHay) {
        Titulo(Con(T(T_HAY), p.version.c_str()));
        Pequeno(Con(T(T_TIENES), NFSMW_VERSION), true);
        const auto& n = Novedades(p);
        if (!n.empty()) {
          Hueco(0.2f);
          ImGui::TextUnformatted(T(T_NOVEDADES));
          for (const std::string& l : n) Pequeno("- " + l, false);
        }
        Hueco(0.2f);
        if (p.shaders != kShaders) {
          ImGui::TextWrapped("%s", Con(T(T_WEB), kWeb).c_str());
          switch (Botones({{"X", ImGuiKey_GamepadFaceUp, ImGuiKey_X, T(T_OMITIR), false},
                           {letra_no, no, ImGuiKey_Escape, T(T_VOLVER), true}})) {
            case 0:
              Omitir(p.version);
              fuera = true;
              break;
            case 1:
              fuera = true;
              break;
          }
          Cerrar();
          if (fuera) cerrando_ = aviso_visto_ = true;
          return;
        }
        Pequeno(Con(T(T_DESCARGA), int((p.nro_bytes + p.toml_bytes + (1 << 20) - 1) >> 20)), true);
        switch (Botones({{"X", ImGuiKey_GamepadFaceUp, ImGuiKey_X, T(T_OMITIR), false},
                         {letra_no, no, ImGuiKey_Escape, T(T_AHORA_NO), false},
                         {letra_si, si, ImGuiKey_Enter, T(T_ACTUALIZAR), true}})) {
          case 0:
            Omitir(p.version);
            fuera = true;
            break;
          case 1:
            fuera = true;
            break;
          case 2:
            PedirDescarga();
            break;
        }
      } else if (fase == Fase::kBajando) {
        Titulo(Con(T(T_BAJANDO), p.version.c_str()));
        const uint64_t hechos = std::min(g_bajados.load(std::memory_order_relaxed), p.nro_bytes);
        const float parte = p.nro_bytes ? float(double(hechos) / double(p.nro_bytes)) : 0.0f;
        Hueco(0.3f);
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, estilo_.accent);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, estilo_.accent_dark);
        ImGui::ProgressBar(parte, ImVec2(-1.0f, estilo_.font_size * 0.5f), "");
        ImGui::PopStyleColor(2);
        char t[64];
        std::snprintf(t, sizeof(t), "%d / %d MB (%d %%)", int(hechos >> 20), int((p.nro_bytes + (1 << 20) - 1) >> 20),
                      int(parte * 100.0f));
        Pequeno(t, false);
        if (Botones({{letra_no, no, ImGuiKey_Escape, T(T_CANCELAR), false}}) == 0)
          g_cancelar.store(true, std::memory_order_relaxed);
      } else if (fase == Fase::kLista) {
        Titulo(Con(T(T_LISTA), p.version.c_str()));
        ImGui::TextWrapped("%s", T(T_CIERRA));
        switch (Botones({{letra_no, no, ImGuiKey_Escape, T(T_SEGUIR), false},
                         {letra_si, si, ImGuiKey_Enter, T(T_CERRAR), true}})) {
          case 0:
            fuera = true;
            break;
          case 1:
            REXLOG_INFO("[actualizacion] cerrar el juego");
            fuera = true;
            if (cerrar_) cerrar_();
            break;
        }
      } else {
        Titulo(T(T_FALLO));
        ImGui::TextWrapped("%s", T(T_FALLO_AYUDA));
        switch (Botones({{letra_no, no, ImGuiKey_Escape, T(T_VOLVER), false},
                         {letra_si, si, ImGuiKey_Enter, T(T_REINTENTAR), true}})) {
          case 0:
            fuera = true;
            break;
          case 1:
            PedirDescarga();
            break;
        }
      }
    }
    Cerrar();
    if (fuera) cerrando_ = aviso_visto_ = true;
  }

  std::function<void()> cerrar_;
  Publicada p_;
  bool aviso_visto_ = false;
  double aviso_desde_ = -1;
  Fase fase_vista_ = Fase::kNada;
};

}  // namespace

rex::ui::ImGuiDialog* CrearDialogo(rex::ui::ImGuiDrawer* dibujante, fs::path config, std::function<int()> idioma,
                                   std::function<void()> cerrar) {
  Arrancar(std::move(config));
  return new Dialogo(dibujante, std::move(idioma), std::move(cerrar));
}

bool HayShaders(int idioma) {
#ifdef __SWITCH__
  if (banjo::renut_gpu::deko3d::PackageAvailable()) return true;
  static const char* const kFaltan[blur::kMenuLanguages] = {
      "The file deko3d_glsl.bin is missing or is not valid. Install the game again with the web installer.",
      "Le fichier deko3d_glsl.bin est absent ou non valide. Réinstallez le jeu avec l'installateur web.",
      "Die Datei deko3d_glsl.bin fehlt oder ist ungültig. Installiere das Spiel erneut mit dem Web-Installer.",
      "Il file deko3d_glsl.bin manca o non è valido. Reinstalla il gioco con l'installer web.",
      "Falta el archivo deko3d_glsl.bin o no es válido. Vuelve a instalar el juego con el instalador web.",
      "Brakuje pliku deko3d_glsl.bin lub jest nieprawidłowy. Zainstaluj grę ponownie instalatorem internetowym.",
      "Файл deko3d_glsl.bin отсутствует или повреждён. Установите игру заново через веб-установщик.",
      "O arquivo deko3d_glsl.bin está ausente ou não é válido. Reinstale o jogo com o instalador web.",
      "deko3d_glsl.bin がないか、正しくありません。Web インストーラーでゲームを再インストールしてください。",
      "deko3d_glsl.bin 파일이 없거나 올바르지 않습니다. 웹 설치 프로그램으로 게임을 다시 설치하세요.",
      "缺少 deko3d_glsl.bin 文件或文件无效。请使用网页安装程序重新安装游戏。",
      "缺少 deko3d_glsl.bin 檔案或檔案無效。請使用網頁安裝程式重新安裝遊戲。"};
  const char* const texto = kFaltan[std::clamp(idioma, 0, int(blur::kMenuLanguages) - 1)];
  REXLOG_ERROR("[shaders] falta deko3d_glsl.bin junto al NRO, o no vale");
  ErrorApplicationConfig c;
  if (R_SUCCEEDED(errorApplicationCreate(&c, texto, kWeb))) errorApplicationShow(&c);
  return false;
#else
  (void)idioma;
  return true;
#endif
}

const char* TextoBoton(BotonComun b, int idioma) {
  static constexpr int kCual[] = {T_SEGUIR, T_CERRAR, T_VOLVER, T_REINTENTAR, T_CANCELAR};
  return kTextos[kCual[int(b)]][std::clamp(idioma, 0, int(blur::kMenuLanguages) - 1)];
}

std::string Textos() {
  std::string s;
  for (const auto& t : kTextos)
    for (const char* x : t) s += x;
  return s;
}

}  // namespace nfsmw::actualizacion

#ifdef __SWITCH__
extern void (*rex_switch_update_combo)();
#endif

namespace nfsmw::actualizacion {

void Arrancar(fs::path config) {
  g_config = std::move(config);
#ifdef __SWITCH__
  if (!REXCVAR_GET(nfsmw_actualizacion) || g_hilo.joinable()) return;
  rex_switch_update_combo = [] {
    if (g_fase.load(std::memory_order_acquire) != Fase::kNada && nfsmw::musica_propia::EnMenus())
      g_abrir.store(true, std::memory_order_release);
  };
  g_hilo = std::thread(Hilo);
#endif
}

}  // namespace nfsmw::actualizacion
