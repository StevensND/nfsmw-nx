//nfsmw - link the MEGA music with a code or a QR, without typing the folder's link.
//
//   - The console makes a one-use P-256 key and asks the service for a code. The service's address is read from
//     <page>/music.json, so it can change without another NRO.
//   - The QR opens <page>#music=<code>.<key fingerprint>. The page signs in to MEGA, makes the folder and sends its link
//     encrypted for that key (the installer's lib/link.js): ECDH, HKDF-SHA256 (info: "nfsmw-nx link <code>") and
//     AES-256-GCM. The service cannot read it.
//   - The link is written to nfsmw.toml (nfsmw_musica_mega) once the folder could be read. The music thread is not
//     touched: the songs play when the game is opened again. The link never appears in the log.
#include "nfsmw_vincular_mega.h"

#include "nfsmw_actualizacion.h"
#include "nfsmw_cuadro.h"
#include "nfsmw_musica_mega.h"
#include "nfsmw_musica_propia.h"
#include "nfsmw_qr.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

#include <rex/cvar.h>
#include <rex/logging.h>

#ifdef __SWITCH__
#include <curl/curl.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/gcm.h>
#include <mbedtls/hkdf.h>
#include <nlohmann/json.hpp>
#include <switch.h>
#endif

REXCVAR_DEFINE_STRING(nfsmw_vincular_pagina, "https://stevensnd.github.io/nfsmw-nx-installer/", "NFSMW",
                      "The page that links the console with the player's MEGA folder (its music.json names the service)");
REXCVAR_DECLARE(std::string, nfsmw_musica_mega);
REXCVAR_DECLARE(std::string, nfsmw_musica_modo);

namespace nfsmw::vincular {
namespace {

namespace fs = std::filesystem;
using Reloj = std::chrono::steady_clock;
using actualizacion::BotonComun;

// ---- Texts: en fr de it es pl ru pt ja ko zh-Hans zh-Hant (game_menu_text.h) ----
enum {
  V_FILA, V_SIN, V_CON, V_CON_N, V_AYUDA, V_CONECTANDO, V_ESCANEA, V_CADUCA, V_LEYENDO, V_HECHO, V_HECHO_N, V_VACIA,
  V_MODO, V_FALLO, V_FALLO_AYUDA, V_FALLO_SERVICIO, V_FALLO_CARPETA, V_FALLO_SD, V_CADUCADO, V_YA, V_YA_AYUDA, V_OTRA, V_QUITAR, V_QUITADA, V_QUITADA_AYUDA, V_CUANTOS
};
const char* const kTextos[V_CUANTOS][blur::kMenuLanguages] = {
    {"Link with MEGA", "Associer à MEGA", "Mit MEGA verknüpfen", "Collega a MEGA", "Vincular con MEGA", "Połącz z MEGA",
     "Привязать MEGA", "Vincular ao MEGA", "MEGA と連携", "MEGA 연결", "连接 MEGA", "連結 MEGA"},
    {"Not linked", "Non associé", "Nicht verknüpft", "Non collegato", "Sin vincular", "Niepołączono", "Не привязано",
     "Não vinculado", "未連携", "연결 안 됨", "未连接", "未連結"},
    {"Linked", "Associé", "Verknüpft", "Collegato", "Vinculado", "Połączono", "Привязано", "Vinculado", "連携済み",
     "연결됨", "已连接", "已連結"},
    {"Linked (songs: %d)", "Associé (chansons : %d)", "Verknüpft (Lieder: %d)", "Collegato (canzoni: %d)",
     "Vinculado (canciones: %d)", "Połączono (utwory: %d)", "Привязано (песни: %d)", "Vinculado (músicas: %d)",
     "連携済み (曲: %d)", "연결됨 (노래: %d)", "已连接（歌曲：%d）", "已連結（歌曲：%d）"},
    {"Plays the songs you keep in your MEGA account. You link it once, with your phone.",
     "Joue les chansons de votre compte MEGA. L'association se fait une seule fois, avec votre téléphone.",
     "Spielt die Lieder aus deinem MEGA-Konto. Einmal mit dem Handy verknüpfen genügt.",
     "Riproduce le canzoni del tuo account MEGA. Si collega una sola volta, con il telefono.",
     "Suenan las canciones que guardes en tu cuenta de MEGA. Se vincula una sola vez, con el móvil.",
     "Odtwarza utwory z twojego konta MEGA. Wystarczy połączyć raz, telefonem.",
     "Воспроизводит песни из вашего аккаунта MEGA. Привязка нужна один раз, с телефона.",
     "Toca as músicas da sua conta MEGA. Basta vincular uma vez, com o celular.",
     "MEGA アカウントに保存した曲を再生します。スマートフォンで一度連携するだけです。",
     "MEGA 계정에 저장한 노래를 재생합니다. 휴대전화로 한 번만 연결하면 됩니다.",
     "播放您 MEGA 账户中的歌曲。用手机连接一次即可。", "播放您 MEGA 帳戶中的歌曲。用手機連結一次即可。"},
    {"Connecting...", "Connexion...", "Verbindung wird hergestellt...", "Connessione...", "Conectando...", "Łączenie...",
     "Подключение...", "Conectando...", "接続中...", "연결 중...", "正在连接...", "正在連線..."},
    {"Scan the QR code with your phone. On a computer, open this page and type the code:",
     "Scannez le code QR avec votre téléphone. Sur un ordinateur, ouvrez cette page et saisissez le code :",
     "Scanne den QR-Code mit dem Handy. Am Computer: Öffne diese Seite und gib den Code ein:",
     "Scansiona il codice QR con il telefono. Su un computer, apri questa pagina e scrivi il codice:",
     "Escanea el QR con el móvil. En un ordenador, abre esta página y escribe el código:",
     "Zeskanuj kod QR telefonem. Na komputerze otwórz tę stronę i wpisz kod:",
     "Отсканируйте QR-код телефоном. На компьютере откройте эту страницу и введите код:",
     "Escaneie o QR code com o celular. No computador, abra esta página e digite o código:",
     "スマートフォンで QR コードを読み取ってください。パソコンではこのページを開いてコードを入力します:",
     "휴대전화로 QR 코드를 스캔하세요. 컴퓨터에서는 이 페이지를 열고 코드를 입력하세요:",
     "请用手机扫描二维码。在电脑上，请打开此页面并输入代码：",
     "請用手機掃描 QR 碼。在電腦上，請開啟此頁面並輸入代碼："},
    {"Expires in %s. Waiting...", "Expire dans %s. En attente...", "Läuft in %s ab. Warten...",
     "Scade tra %s. In attesa...", "Caduca en %s. Esperando...", "Wygasa za %s. Oczekiwanie...",
     "Истекает через %s. Ожидание...", "Expira em %s. Aguardando...", "残り %s。待機中...", "%s 후 만료. 대기 중...",
     "%s 后过期。正在等待...", "%s 後過期。正在等待..."},
    {"Reading your songs...", "Lecture de vos chansons...", "Deine Lieder werden gelesen...",
     "Lettura delle tue canzoni...", "Leyendo tus canciones...", "Odczytywanie twoich utworów...", "Чтение ваших песен...",
     "Lendo suas músicas...", "曲を読み込み中...", "노래를 읽는 중...", "正在读取您的歌曲...", "正在讀取您的歌曲..."},
    {"Console linked", "Console associée", "Konsole verknüpft", "Console collegata", "Consola vinculada",
     "Konsola połączona", "Консоль привязана", "Console vinculado", "連携しました", "연결되었습니다", "主机已连接",
     "主機已連結"},
    {"Songs in your folder: %d. They play the next time you open the game.",
     "Chansons dans votre dossier : %d. Elles seront jouées au prochain démarrage du jeu.",
     "Lieder in deinem Ordner: %d. Sie werden beim nächsten Start des Spiels gespielt.",
     "Canzoni nella tua cartella: %d. Suoneranno al prossimo avvio del gioco.",
     "Canciones en tu carpeta: %d. Sonarán la próxima vez que abras el juego.",
     "Utwory w twoim folderze: %d. Zabrzmią po ponownym uruchomieniu gry.",
     "Песен в вашей папке: %d. Они зазвучат при следующем запуске игры.",
     "Músicas na sua pasta: %d. Elas tocam na próxima vez que você abrir o jogo.",
     "フォルダーの曲数: %d。次回ゲームを起動すると再生されます。",
     "폴더의 노래 수: %d. 다음에 게임을 실행하면 재생됩니다.", "文件夹中的歌曲：%d。下次打开游戏时播放。",
     "資料夾中的歌曲：%d。下次開啟遊戲時播放。"},
    {"Your folder has no songs yet. Add your MP3 files on the page, then close the game and open it again.",
     "Votre dossier ne contient pas encore de chansons. Ajoutez vos fichiers MP3 sur la page, puis relancez le jeu.",
     "Dein Ordner enthält noch keine Lieder. Füge deine MP3-Dateien auf der Seite hinzu und starte das Spiel neu.",
     "La tua cartella non contiene ancora canzoni. Aggiungi i file MP3 nella pagina, poi chiudi e riapri il gioco.",
     "Tu carpeta aún no tiene canciones. Añade tus MP3 en la página y después cierra y vuelve a abrir el juego.",
     "W twoim folderze nie ma jeszcze utworów. Dodaj pliki MP3 na stronie, a potem uruchom grę ponownie.",
     "В вашей папке пока нет песен. Добавьте файлы MP3 на странице, затем перезапустите игру.",
     "Sua pasta ainda não tem músicas. Adicione seus MP3 na página e depois feche e abra o jogo novamente.",
     "フォルダーにまだ曲がありません。ページで MP3 を追加してから、ゲームを再起動してください。",
     "폴더에 아직 노래가 없습니다. 페이지에서 MP3를 추가한 다음 게임을 다시 실행하세요.",
     "您的文件夹中还没有歌曲。请在页面上添加 MP3，然后重新打开游戏。",
     "您的資料夾中還沒有歌曲。請在頁面上新增 MP3，然後重新開啟遊戲。"},
    {"Only the game's songs are set to play. Change it in the Music tab.",
     "Seules les chansons du jeu sont activées. Modifiez ce réglage dans l'onglet Musique.",
     "Derzeit werden nur die Lieder des Spiels gespielt. Ändere das im Tab Musik.",
     "Ora suonano solo le canzoni del gioco. Cambialo nella scheda Musica.",
     "Ahora solo suenan las canciones del juego. Cámbialo en la pestaña Música.",
     "Obecnie odtwarzane są tylko utwory z gry. Zmień to w karcie Muzyka.",
     "Сейчас играют только песни игры. Измените это на вкладке «Музыка».",
     "No momento só tocam as músicas do jogo. Mude isso na aba Música.",
     "現在はゲームの曲だけが再生されます。「音楽」タブで変更してください。",
     "지금은 게임의 노래만 재생됩니다. 음악 탭에서 변경하세요.", "当前仅播放游戏自带歌曲。请在“音乐”选项卡中更改。",
     "目前僅播放遊戲內建歌曲。請在「音樂」分頁中變更。"},
    {"Could not link", "Échec de l'association", "Verknüpfung fehlgeschlagen", "Impossibile collegare",
     "No se ha podido vincular", "Nie udało się połączyć", "Не удалось привязать", "Não foi possível vincular",
     "連携できませんでした", "연결하지 못했습니다", "连接失败", "連結失敗"},
    {"Check the console's internet connection. Nothing has changed.",
     "Vérifiez la connexion Internet de la console. Rien n'a été modifié.",
     "Prüfe die Internetverbindung der Konsole. Es wurde nichts geändert.",
     "Controlla la connessione a Internet della console. Non è cambiato nulla.",
     "Comprueba la conexión a internet de la consola. No ha cambiado nada.",
     "Sprawdź połączenie konsoli z internetem. Nic się nie zmieniło.",
     "Проверьте подключение консоли к интернету. Ничего не изменилось.",
     "Verifique a conexão do console com a internet. Nada mudou.",
     "本体のインターネット接続を確認してください。設定は変更されていません。",
     "본체의 인터넷 연결을 확인하세요. 변경된 내용은 없습니다.", "请检查主机的网络连接。没有任何更改。",
     "請檢查主機的網路連線。沒有任何變更。"},
    {"The linking service is not available right now. Try again later. Nothing has changed.",
     "Le service d'association n'est pas disponible pour le moment. Réessayez plus tard. Rien n'a été modifié.",
     "Der Verknüpfungsdienst ist derzeit nicht verfügbar. Versuche es später erneut. Es wurde nichts geändert.",
     "Il servizio di collegamento non è al momento disponibile. Riprova più tardi. Non è cambiato nulla.",
     "El servicio para vincular no está disponible ahora mismo. Prueba más tarde. No ha cambiado nada.",
     "Usługa łączenia jest teraz niedostępna. Spróbuj później. Nic się nie zmieniło.",
     "Служба привязки сейчас недоступна. Попробуйте позже. Ничего не изменилось.",
     "O serviço de vinculação não está disponível no momento. Tente mais tarde. Nada mudou.",
     "連携サービスは現在利用できません。後でもう一度お試しください。設定は変更されていません。",
     "현재 연결 서비스를 이용할 수 없습니다. 나중에 다시 시도하세요. 변경된 내용은 없습니다.",
     "连接服务目前不可用。请稍后再试。没有任何更改。", "連結服務目前無法使用。請稍後再試。沒有任何變更。"},
    {"Your MEGA folder could not be read. Try again. Nothing has changed.",
     "Impossible de lire votre dossier MEGA. Réessayez. Rien n'a été modifié.",
     "Dein MEGA-Ordner konnte nicht gelesen werden. Versuche es erneut. Es wurde nichts geändert.",
     "Impossibile leggere la tua cartella MEGA. Riprova. Non è cambiato nulla.",
     "No se ha podido leer tu carpeta de MEGA. Inténtalo otra vez. No ha cambiado nada.",
     "Nie udało się odczytać folderu MEGA. Spróbuj ponownie. Nic się nie zmieniło.",
     "Не удалось прочитать вашу папку MEGA. Попробуйте ещё раз. Ничего не изменилось.",
     "Não foi possível ler sua pasta do MEGA. Tente novamente. Nada mudou.",
     "MEGA フォルダーを読み込めませんでした。もう一度お試しください。設定は変更されていません。",
     "MEGA 폴더를 읽지 못했습니다. 다시 시도하세요. 변경된 내용은 없습니다.",
     "无法读取您的 MEGA 文件夹。请重试。没有任何更改。", "無法讀取您的 MEGA 資料夾。請重試。沒有任何變更。"},
    {"The change could not be saved to the SD card.", "Impossible d'enregistrer la modification sur la carte SD.",
     "Die Änderung konnte nicht auf der SD-Karte gespeichert werden.", "Impossibile salvare la modifica sulla scheda SD.",
     "No se ha podido guardar el cambio en la tarjeta SD.", "Nie udało się zapisać zmiany na karcie SD.",
     "Не удалось сохранить изменение на карте SD.", "Não foi possível salvar a alteração no cartão SD.",
     "変更を SD カードに保存できませんでした。", "변경 내용을 SD 카드에 저장하지 못했습니다.",
     "无法将更改保存到 SD 卡。", "無法將變更儲存到 SD 卡。"},
    {"The code has expired", "Le code a expiré", "Der Code ist abgelaufen", "Il codice è scaduto",
     "El código ha caducado", "Kod wygasł", "Срок действия кода истёк", "O código expirou", "コードの有効期限が切れました",
     "코드가 만료되었습니다", "代码已过期", "代碼已過期"},
    {"This console is already linked", "Cette console est déjà associée", "Diese Konsole ist bereits verknüpft",
     "Questa console è già collegata", "Esta consola ya está vinculada", "Ta konsola jest już połączona",
     "Эта консоль уже привязана", "Este console já está vinculado", "この本体は連携済みです",
     "이 본체는 이미 연결되어 있습니다", "此主机已连接", "此主機已連結"},
    {"To add or remove songs, use the Music page: %s", "Pour ajouter ou retirer des chansons, utilisez la page Musique : %s",
     "Lieder hinzufügen oder entfernen kannst du auf der Musik-Seite: %s",
     "Per aggiungere o togliere canzoni, usa la pagina Musica: %s",
     "Para añadir o quitar canciones, usa la página de Música: %s", "Aby dodać lub usunąć utwory, użyj strony Muzyka: %s",
     "Добавить или удалить песни можно на странице «Музыка»: %s",
     "Para adicionar ou remover músicas, use a página Música: %s", "曲の追加と削除は「音楽」ページで行えます: %s",
     "노래를 추가하거나 삭제하려면 음악 페이지를 이용하세요: %s", "如需添加或删除歌曲，请使用“音乐”页面：%s",
     "如需新增或刪除歌曲，請使用「音樂」頁面：%s"},
    {"Link again", "Associer à nouveau", "Neu verknüpfen", "Collega di nuovo", "Vincular otra vez", "Połącz ponownie",
     "Привязать заново", "Vincular novamente", "もう一度連携", "다시 연결", "重新连接", "重新連結"},
    {"Unlink", "Dissocier", "Trennen", "Scollega", "Desvincular", "Odłącz", "Отвязать", "Desvincular", "連携を解除",
     "연결 해제", "断开连接", "解除連結"},
    {"Console unlinked", "Console dissociée", "Konsole getrennt", "Console scollegata", "Consola desvinculada",
     "Konsola odłączona", "Консоль отвязана", "Console desvinculado", "連携を解除しました", "연결이 해제되었습니다",
     "主机已断开连接", "主機已解除連結"},
    {"Your songs stay in your MEGA account. They stop playing the next time you open the game.",
     "Vos chansons restent sur votre compte MEGA. Elles ne seront plus jouées au prochain démarrage du jeu.",
     "Deine Lieder bleiben in deinem MEGA-Konto. Ab dem nächsten Start des Spiels werden sie nicht mehr gespielt.",
     "Le tue canzoni restano nel tuo account MEGA. Non suoneranno più dal prossimo avvio del gioco.",
     "Tus canciones siguen en tu cuenta de MEGA. Dejarán de sonar la próxima vez que abras el juego.",
     "Twoje utwory pozostają na koncie MEGA. Po ponownym uruchomieniu gry przestaną być odtwarzane.",
     "Ваши песни остаются в аккаунте MEGA. При следующем запуске игры они перестанут звучать.",
     "Suas músicas continuam na sua conta MEGA. Elas param de tocar na próxima vez que você abrir o jogo.",
     "曲は MEGA アカウントに残ります。次回ゲームを起動すると再生されなくなります。",
     "노래는 MEGA 계정에 그대로 남습니다. 다음에 게임을 실행하면 재생되지 않습니다.",
     "您的歌曲仍保留在 MEGA 账户中。下次打开游戏时将不再播放。", "您的歌曲仍保留在 MEGA 帳戶中。下次開啟遊戲時將不再播放。"},
};

template <typename V>
std::string Con(const char* formato, V valor) {
  char b[512];
  std::snprintf(b, sizeof(b), formato, valor);
  return b;
}

// ---- What the thread and the window share ----
enum class Fase { kYa, kConectando, kCodigo, kLeyendo, kGuardando, kHecho, kFallo, kCaducado, kQuitada };
std::mutex g_mutex;  // everything in this group
std::condition_variable g_cambio;
Fase g_fase = Fase::kConectando;
std::string g_codigo, g_direccion;  // "K7Q4ZM" and what the QR carries
Reloj::time_point g_fin;
uint32_t g_pedida = 0;  // the request the thread attends to; it changes on cancelling or asking for another
bool g_hay_peticion = false;
bool g_vinculada = false, g_leida = false;  // there is a link; the cvar's has been looked at
fs::path g_config;

std::atomic<int> g_motivo{V_FALLO_AYUDA};  // the text that explains kFallo
std::atomic<bool> g_abrir{false};  // the menu's row

bool Vinculada() {  // with g_mutex
  if (!g_leida) {
    g_vinculada = !REXCVAR_GET(nfsmw_musica_mega).empty();
    g_leida = true;
  }
  return g_vinculada;
}

bool Guardar(const std::string& enlace) {
  const bool bien = blur::GameMenuWriteKey(g_config, "nfsmw_musica_mega", "\"" + enlace + "\"");
  REXLOG_INFO("[vincular] {}{}", enlace.empty() ? "desvinculada" : "enlace guardado", bien ? "" : ": NO se puede escribir el toml");
  if (!bien) g_motivo = V_FALLO_SD;
  if (bien) nfsmw::musica_propia::CarpetaVinculada(enlace);
  if (bien) {
    std::lock_guard<std::mutex> l(g_mutex);
    g_vinculada = !enlace.empty();
    g_leida = true;
  }
  return bien;
}

std::string Pagina() {
  std::string p = REXCVAR_GET(nfsmw_vincular_pagina);
  if (p.empty() || p.back() != '/') p += '/';
  return p;
}
std::string PaginaCorta() {  // to be read and typed: without https://, and straight to the music section
  std::string p = Pagina();
  const size_t a = p.find("://");
  if (a != std::string::npos) p.erase(0, a + 3);
  return p + "#music";
}

#ifdef __SWITCH__
std::thread g_hilo;  // persistent: on the Switch a detached thread closes the game

bool Sigue(uint32_t peticion) {
  std::lock_guard<std::mutex> l(g_mutex);
  return g_pedida == peticion;
}
bool Poner(uint32_t peticion, Fase fase) {  // false if the player has left it
  std::lock_guard<std::mutex> l(g_mutex);
  if (g_pedida != peticion) return false;
  g_fase = fase;
  return true;
}

size_t Recibir(char* p, size_t tam, size_t n, void* u) {
  auto& s = *static_cast<std::string*>(u);
  if (s.size() + tam * n > 16384) return 0;
  s.append(p, tam * n);
  return tam * n;
}

// null body: GET. Returns the HTTP code, or 0 without a connection.
long Http(const std::string& url, const nlohmann::json* cuerpo, uint32_t peticion, nlohmann::json& respuesta) {
  std::string error;
  if (Sigue(peticion)) g_motivo = V_FALLO_AYUDA;
  if (!nfsmw::mega::IniciarRed(error)) return 0;
  CURL* c = curl_easy_init();
  if (!c) return 0;
  const std::string envio = cuerpo ? cuerpo->dump() : std::string();
  std::string texto;
  curl_slist* cabeceras = nullptr;
  curl_easy_setopt(c, CURLOPT_URL, url.c_str());
  curl_easy_setopt(c, CURLOPT_USERAGENT, "nfsmw-nx");
  curl_easy_setopt(c, CURLOPT_PROTOCOLS, long(url.rfind("http://", 0) == 0 ? CURLPROTO_HTTP : CURLPROTO_HTTPS));
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
  curl_easy_setopt(c, CURLOPT_TIMEOUT, 15L);
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, Recibir);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &texto);
  curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(c, CURLOPT_XFERINFODATA, &peticion);
  curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION,
                   +[](void* p, curl_off_t, curl_off_t, curl_off_t, curl_off_t) { return Sigue(*static_cast<uint32_t*>(p)) ? 0 : 1; });
  if (cuerpo) {
    cabeceras = curl_slist_append(cabeceras, "Content-Type: application/json");
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, cabeceras);
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, envio.c_str());
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, long(envio.size()));
  }
  const CURLcode r = curl_easy_perform(c);
  long codigo = 0;
  curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &codigo);
  curl_slist_free_all(cabeceras);
  curl_easy_cleanup(c);
  if (r != CURLE_OK) {
    if (Sigue(peticion)) REXLOG_INFO("[vincular] sin conexion: {}", curl_easy_strerror(r));
    return 0;
  }
  // Someone answered: if something fails from here on, it is not the console's connection.
  if (Sigue(peticion)) g_motivo = V_FALLO_SERVICIO;
  if (codigo != 200) REXLOG_INFO("[vincular] respuesta HTTP {}", codigo);
  respuesta = nlohmann::json::parse(texto, nullptr, false);
  return respuesta.is_object() ? codigo : 0;
}

std::string Texto(const nlohmann::json& j, const char* k) {
  const auto it = j.find(k);
  return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

constexpr char k64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
std::string A64(const uint8_t* d, size_t n) {
  std::string s;
  uint32_t v = 0;
  int bits = 0;
  for (size_t i = 0; i < n; ++i) {
    v = v << 8 | d[i];
    for (bits += 8; bits >= 6;) s += k64[(v >> (bits -= 6)) & 63];
  }
  if (bits) s += k64[(v << (6 - bits)) & 63];
  return s;
}
std::vector<uint8_t> De64(const std::string& s) {
  std::vector<uint8_t> d;
  uint32_t v = 0;
  int bits = 0;
  for (const char ch : s) {
    const char* p = ch ? std::strchr(k64, ch) : nullptr;
    if (!p) return {};
    v = v << 6 | uint32_t(p - k64);
    if ((bits += 6) >= 8) d.push_back(uint8_t(v >> (bits -= 8)));
  }
  return d;
}

int Azar(void*, unsigned char* d, size_t n) {
  randomGet(d, n);
  return 0;
}

class Clave {  // the one-use key
 public:
  Clave() {
    mbedtls_ecp_group_init(&g_);
    mbedtls_mpi_init(&d_);
    mbedtls_ecp_point_init(&q_);
  }
  ~Clave() {
    mbedtls_ecp_point_free(&q_);
    mbedtls_mpi_free(&d_);
    mbedtls_ecp_group_free(&g_);
  }
  Clave(const Clave&) = delete;
  Clave& operator=(const Clave&) = delete;

  bool Hacer() {
    size_t n = 0;
    return mbedtls_ecp_group_load(&g_, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
           mbedtls_ecp_gen_keypair(&g_, &d_, &q_, Azar, nullptr) == 0 &&
           mbedtls_ecp_point_write_binary(&g_, &q_, MBEDTLS_ECP_PF_UNCOMPRESSED, &n, publica, sizeof(publica)) == 0 &&
           n == sizeof(publica);
  }

  bool Descifrar(const std::string& codigo, const nlohmann::json& j, std::string& claro) {
    const std::vector<uint8_t> epk = De64(Texto(j, "epk")), iv = De64(Texto(j, "iv")), caja = De64(Texto(j, "box"));
    if (epk.size() != 65 || iv.size() != 12 || caja.size() <= 16) return false;
    mbedtls_ecp_point suyo;
    mbedtls_mpi comun;
    mbedtls_ecp_point_init(&suyo);
    mbedtls_mpi_init(&comun);
    uint8_t x[32], clave[32];
    const std::string info = "nfsmw-nx link " + codigo;
    bool bien = mbedtls_ecp_point_read_binary(&g_, &suyo, epk.data(), epk.size()) == 0 &&
                mbedtls_ecp_check_pubkey(&g_, &suyo) == 0 &&
                mbedtls_ecdh_compute_shared(&g_, &comun, &suyo, &d_, Azar, nullptr) == 0 &&
                mbedtls_mpi_write_binary(&comun, x, sizeof(x)) == 0 &&
                mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), nullptr, 0, x, sizeof(x),
                             reinterpret_cast<const uint8_t*>(info.data()), info.size(), clave, sizeof(clave)) == 0;
    mbedtls_mpi_free(&comun);
    mbedtls_ecp_point_free(&suyo);
    if (bien) {
      const size_t n = caja.size() - 16;
      claro.resize(n);
      mbedtls_gcm_context gcm;
      mbedtls_gcm_init(&gcm);
      bien = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, clave, 256) == 0 &&
             mbedtls_gcm_auth_decrypt(&gcm, n, iv.data(), iv.size(), nullptr, 0, caja.data() + n, 16, caja.data(),
                                      reinterpret_cast<uint8_t*>(claro.data())) == 0;
      mbedtls_gcm_free(&gcm);
    }
    return bien;
  }

  uint8_t publica[65]{};

 private:
  mbedtls_ecp_group g_;
  mbedtls_mpi d_;
  mbedtls_ecp_point q_;
};

// https://mega.nz/folder/<8>#<22>, and nothing else: it goes between quotes in the toml.
bool EnlaceBueno(const std::string& s) {
  constexpr const char* kInicio = "https://mega.nz/folder/";
  const size_t n = std::strlen(kInicio);
  if (s.size() != n + 8 + 1 + 22 || s.rfind(kInicio, 0) != 0 || s[n + 8] != '#') return false;
  for (size_t i = n; i < s.size(); ++i)
    if (i != n + 8 && !std::strchr(k64, s[i])) return false;
  return true;
}

// Waits without sleeping too long: it returns as soon as the player cancels.
bool Esperar(uint32_t peticion, int ms) {
  std::unique_lock<std::mutex> l(g_mutex);
  g_cambio.wait_for(l, std::chrono::milliseconds(ms), [&] { return g_pedida != peticion; });
  return g_pedida == peticion;
}

Fase Vincular(uint32_t yo) {
  nlohmann::json r;
  const std::string pagina = Pagina();
  if (Http(pagina + "music.json", nullptr, yo, r) != 200) return Fase::kFallo;
  std::string servicio = Texto(r, "service");
  while (!servicio.empty() && servicio.back() == '/') servicio.pop_back();
  const bool de_prueba = pagina.rfind("http://", 0) == 0;  // the page served from the PC
  if (servicio.rfind("https://", 0) != 0 && !(de_prueba && servicio.rfind("http://", 0) == 0)) {
    REXLOG_INFO("[vincular] music.json no dice donde esta el servicio");
    return Fase::kFallo;
  }
  Clave clave;
  if (!clave.Hacer()) return Fase::kFallo;
  const nlohmann::json nueva = {{"pub", A64(clave.publica, sizeof(clave.publica))}};
  const long estado = Http(servicio + "/new", &nueva, yo, r);
  const std::string codigo = Texto(r.is_object() ? r : nlohmann::json::object(), "code");
  const std::string ficha = Texto(r.is_object() ? r : nlohmann::json::object(), "token");
  if (estado != 200 || codigo.size() != 6 || ficha.empty()) {
    REXLOG_INFO("[vincular] el servicio no da un codigo ({})", estado);
    return Fase::kFallo;
  }
  const auto ttl = r.find("ttl");
  const int segundos = ttl != r.end() && ttl->is_number_integer() ? std::clamp(ttl->get<int>(), 30, 3600) : 600;
  uint8_t huella[SHA256_HASH_SIZE];
  sha256CalculateHash(huella, clave.publica, sizeof(clave.publica));
  const auto fin = Reloj::now() + std::chrono::seconds(segundos);
  {
    std::lock_guard<std::mutex> l(g_mutex);
    if (g_pedida != yo) return Fase::kFallo;
    g_codigo = codigo;
    g_direccion = pagina + "#music=" + codigo + "." + A64(huella, 8);
    g_fin = fin;
    g_fase = Fase::kCodigo;
  }
  REXLOG_INFO("[vincular] codigo en pantalla, {} s", segundos);
  const nlohmann::json pregunta = {{"code", codigo}, {"token", ficha}};
  for (;;) {
    if (!Esperar(yo, 3000)) return Fase::kFallo;
    if (Reloj::now() >= fin) return Fase::kCaducado;
    const long e = Http(servicio + "/poll", &pregunta, yo, r);
    if (e == 404) return Fase::kCaducado;
    if (e == 200 && Texto(r, "state") == "done") break;  // the rest (a network cut): it asks again
  }
  if (!Poner(yo, Fase::kLeyendo)) return Fase::kFallo;
  std::string enlace;
  if (!clave.Descifrar(codigo, r, enlace) || !EnlaceBueno(enlace)) {
    REXLOG_INFO("[vincular] lo recibido no es un enlace de una carpeta");
    return Fase::kFallo;
  }
  for (int intento = 0;; ++intento) {
    std::vector<nfsmw::mega::Fichero> ficheros;
    std::vector<nfsmw::mega::Carpeta> carpetas;
    std::string error;
    if (nfsmw::mega::Listar(enlace, ficheros, carpetas, error)) break;
    REXLOG_INFO("[vincular] no se puede leer la carpeta: {}", error);
    if (!Esperar(yo, 2000)) return Fase::kFallo;
    if (intento >= 2) {
      g_motivo = V_FALLO_CARPETA;
      return Fase::kFallo;
    }
  }
  if (!Poner(yo, Fase::kGuardando)) return Fase::kFallo;
  if (!Guardar(enlace)) return Fase::kFallo;
  REXLOG_INFO("[vincular] vinculada: {} canciones", nfsmw::mega::Canciones());
  return Fase::kHecho;
}

void Hilo() {
  // Like the update's thread: below the game's threads and on the system's core.
  svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3E);
  svcSetThreadCoreMask(CUR_THREAD_HANDLE, 3, 1u << 3);
  for (;;) {
    uint32_t yo;
    {
      std::unique_lock<std::mutex> l(g_mutex);
      g_cambio.wait(l, [] { return g_hay_peticion; });
      g_hay_peticion = false;
      yo = g_pedida;
    }
    Poner(yo, Vincular(yo));
  }
}
#endif  // __SWITCH__

void Pedir() {
  {
    std::lock_guard<std::mutex> l(g_mutex);
    ++g_pedida;
    g_hay_peticion = true;
    g_fase = Fase::kConectando;
#ifndef __SWITCH__
    g_fase = Fase::kFallo;
#endif
  }
#ifdef __SWITCH__
  if (!g_hilo.joinable()) g_hilo = std::thread(Hilo);
#endif
  g_cambio.notify_all();
}

void Cancelar() {
  {
    std::lock_guard<std::mutex> l(g_mutex);
    ++g_pedida;
    g_hay_peticion = false;
  }
  g_cambio.notify_all();
}

// ---- The window ----
class Dialogo final : public Cuadro {
 public:
  Dialogo(rex::ui::ImGuiDrawer* d, std::function<int()> idioma, std::function<void()> menu, std::function<void()> cerrar)
      : Cuadro(d, std::move(idioma)), menu_(std::move(menu)), cerrar_(std::move(cerrar)) {}

  bool WantsFrame() const override { return abierto_ || entrando_ || g_abrir.load(std::memory_order_relaxed); }

 protected:
  void OnDraw(ImGuiIO& io) override {
    if (g_abrir.exchange(false, std::memory_order_acq_rel) && !abierto_ && !entrando_) {
      entrando_ = true;
      if (menu_) menu_();  // closes it; lets go of the controller when no button is held
    }
    if (entrando_ && !rex::ui::GameInputBlocked()) {
      entrando_ = false;
      abierto_ = true;
      cerrando_ = soltado_ = false;
      rex::ui::SetGameInputBlocked(true);
      bool ya;
      {
        std::lock_guard<std::mutex> l(g_mutex);
        ya = Vinculada();
        if (ya) g_fase = Fase::kYa;
      }
      if (!ya) Pedir();
      REXLOG_INFO("[vincular] cuadro abierto");
    }
    if (!abierto_) return;
    rex::ui::NoteGameInputBlockDrawn();
    if (cerrando_) {
      if (!AlgunBoton()) {
        rex::ui::SetGameInputBlocked(false);
        abierto_ = cerrando_ = false;
        if (al_menu_ && menu_) menu_();
      }
      return;
    }
    if (!soltado_ && !AlgunBoton()) soltado_ = true;
    Ventana(io);
  }

 private:
  const char* T(int i) const { return kTextos[i][fila_]; }
  const char* B(BotonComun b) const { return actualizacion::TextoBoton(b, fila_); }
  void Salir(bool al_menu) {
    Cancelar();
    cerrando_ = true;
    al_menu_ = al_menu;
  }

  void DibujarCodigo(ImGuiIO& io, const std::string& codigo, const std::string& direccion, Reloj::time_point fin) {
    if (direccion != qr_de_) {
      qr_de_ = direccion;
      hay_qr_ = qr::Hacer(direccion, qr_);
    }
    if (hay_qr_) {  // with its margin of 4 modules, in whole pixels
      const float m = std::max(2.0f, std::floor(io.DisplaySize.y * 0.42f / float(qr::kLado + 8)));
      const float lado = m * float(qr::kLado + 8);
      const ImVec2 c = ImGui::GetCursorScreenPos(), o(std::floor(c.x), std::floor(c.y));
      ImDrawList* d = ImGui::GetWindowDrawList();
      d->AddRectFilled(o, ImVec2(o.x + lado, o.y + lado), IM_COL32_WHITE);
      for (int f = 0; f < qr::kLado; ++f)
        for (int a = 0; a < qr::kLado;) {
          int b = a;
          while (b < qr::kLado && qr_[size_t(f)][size_t(b)]) ++b;
          if (b > a)
            d->AddRectFilled(ImVec2(o.x + float(a + 4) * m, o.y + float(f + 4) * m),
                             ImVec2(o.x + float(b + 4) * m, o.y + float(f + 5) * m), IM_COL32_BLACK);
          a = b + 1;
        }
      ImGui::Dummy(ImVec2(lado, lado));
      ImGui::SameLine(0.0f, estilo_.font_size);
    }
    ImGui::BeginGroup();
    Pequeno(T(V_ESCANEA), false);
    Hueco(0.2f);
    Titulo(PaginaCorta());
    Hueco(0.3f);
    ImGui::PushFont(estilo_.font, estilo_.font_size * 2.0f);
    ImGui::TextUnformatted((codigo.substr(0, 3) + "-" + codigo.substr(3)).c_str());
    ImGui::PopFont();
    Hueco(0.3f);
    const int s = int(std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::seconds>(fin - Reloj::now()).count()));
    char t[16];
    std::snprintf(t, sizeof(t), "%d:%02d", s / 60, s % 60);
    Pequeno(Con(T(V_CADUCA), t), true);
    ImGui::EndGroup();
  }

  void Ventana(ImGuiIO& io) {
    Fase fase;
    std::string codigo, direccion;
    Reloj::time_point fin;
    {
      std::lock_guard<std::mutex> l(g_mutex);
      fase = g_fase;
      codigo = g_codigo;
      direccion = g_direccion;
      fin = g_fin;
    }
    if (fase != vista_) {
      vista_ = fase;
      soltado_ = false;  // one screen's button is not valid for the next
    }
    // Accept and back follow the layout, as in the new version's window.
    const bool por_letra = io.ConfigNavSwapGamepadButtons;
    const ImGuiKey si = por_letra ? ImGuiKey_GamepadFaceRight : ImGuiKey_GamepadFaceDown;
    const ImGuiKey no = por_letra ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight;
    const char* const letra_si = por_letra ? "A" : "B";
    const char* const letra_no = por_letra ? "B" : "A";
    auto volver = [&](BotonComun b, bool principal = false) {
      return Boton{letra_no, no, ImGuiKey_Escape, B(b), principal};
    };
    auto aceptar = [&](const char* t) { return Boton{letra_si, si, ImGuiKey_Enter, t, true}; };
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 110));
    if (Abrir(io, "##nfsmw_vincular", ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImVec2(0.5f, 0.5f), 0.7f)) {
      switch (fase) {
        case Fase::kYa:
          Titulo(T(V_YA));
          ImGui::TextWrapped("%s", Con(T(V_YA_AYUDA), ("\n" + PaginaCorta()).c_str()).c_str());
          switch (Botones({{"X", ImGuiKey_GamepadFaceUp, ImGuiKey_X, T(V_QUITAR), false},
                           volver(BotonComun::kVolver), aceptar(T(V_OTRA))})) {
            case 0: {
              const bool bien = Guardar("");
              std::lock_guard<std::mutex> l(g_mutex);
              g_fase = bien ? Fase::kQuitada : Fase::kFallo;
              break;
            }
            case 1: Salir(true); break;
            case 2: Pedir(); break;
          }
          break;
        case Fase::kConectando:
        case Fase::kCodigo:
        case Fase::kLeyendo:
        case Fase::kGuardando:
          Titulo(T(V_FILA));
          Hueco(0.2f);
          if (fase == Fase::kCodigo)
            DibujarCodigo(io, codigo, direccion, fin);
          else
            ImGui::TextWrapped("%s", T(fase == Fase::kConectando ? V_CONECTANDO : V_LEYENDO));
          if (fase != Fase::kGuardando && Botones({volver(BotonComun::kCancelar)}) == 0) Salir(true);
          break;
        case Fase::kHecho: {
          Titulo(T(V_HECHO));
          const int n = nfsmw::mega::Canciones();
          ImGui::TextWrapped("%s", n > 0 ? Con(T(V_HECHO_N), n).c_str() : T(V_VACIA));
          if (REXCVAR_GET(nfsmw_musica_modo) == "juego") ImGui::TextWrapped("%s", T(V_MODO));
          Final(volver(BotonComun::kSeguir), aceptar(B(BotonComun::kCerrar)));
          break;
        }
        case Fase::kQuitada:
          Titulo(T(V_QUITADA));
          ImGui::TextWrapped("%s", T(V_QUITADA_AYUDA));
          Final(volver(BotonComun::kSeguir), aceptar(B(BotonComun::kCerrar)));
          break;
        case Fase::kFallo:
        case Fase::kCaducado:
          Titulo(T(fase == Fase::kFallo ? V_FALLO : V_CADUCADO));
          if (fase == Fase::kFallo) ImGui::TextWrapped("%s", T(g_motivo.load()));
          switch (Botones({volver(BotonComun::kVolver), aceptar(B(BotonComun::kReintentar))})) {
            case 0: Salir(true); break;
            case 1: Pedir(); break;
          }
          break;
      }
    }
    Cerrar();
  }

  void Final(const Boton& seguir, const Boton& cerrar) {
    switch (Botones({seguir, cerrar})) {
      case 0: Salir(false); break;
      case 1:
        REXLOG_INFO("[vincular] cerrar el juego");
        Salir(false);
        if (cerrar_) cerrar_();
        break;
    }
  }

  std::function<void()> menu_, cerrar_;
  bool entrando_ = false, al_menu_ = false, hay_qr_ = false;
  Fase vista_ = Fase::kYa;
  std::string qr_de_;
  qr::Codigo qr_{};
};

}  // namespace

rex::ui::ImGuiDialog* CrearDialogo(rex::ui::ImGuiDrawer* dibujante, fs::path config, std::function<int()> idioma,
                                   std::function<void()> menu, std::function<void()> cerrar) {
  g_config = std::move(config);
  return new Dialogo(dibujante, std::move(idioma), std::move(menu), std::move(cerrar));
}

blur::GameMenuDialog::Setting FilaDelMenu(int idioma) {
  const int i = std::clamp(idioma, 0, int(blur::kMenuLanguages) - 1);
  bool vinculada;
  {
    std::lock_guard<std::mutex> l(g_mutex);
    vinculada = Vinculada();
  }
  const int n = nfsmw::mega::Canciones();
  blur::GameMenuDialog::Setting f;
  f.label = kTextos[V_FILA][i];
  f.key = "#mega";
  f.help = kTextos[V_AYUDA][i];
  f.always_in_file = false;
  f.value = f.running = -1;
  f.custom = !vinculada ? kTextos[V_SIN][i] : n < 0 ? kTextos[V_CON][i] : Con(kTextos[V_CON_N][i], n);
  f.button = true;
  f.act = [](int) { g_abrir.store(true, std::memory_order_release); };
  return f;
}

std::string Textos() {
  std::string s;
  for (const auto& t : kTextos)
    for (const char* x : t) s += x;
  return s;
}

}  // namespace nfsmw::vincular
