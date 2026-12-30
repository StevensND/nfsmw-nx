// blur-nx (2026-11-18): the game menu.
//
// Tabs (port 1865, game_menu_pages.h): Graphics, Controls, a game's own rows, System and Achievements, each with a list on top
// that says which of its pages is shown. Controls has a page a player (the Switch buttons that press each Xbox 360 button,
// input_p1_* ... input_p4_*), one for the sticks and one for rumble and the Joy-Cons. Achievements: the game's own list, names,
// gamerscores and images, read from its default.xex at run time: nothing of the game's is in the NRO.
//
// - Opened by A+B+X+Y+L+R held together (switch_input_driver.cpp sends F8, this dialog's bind; F8 on the PC too).
//   The six buttons still held are ignored until they are released.
// - Closed by + (Start; Escape or F8 on the PC). The game sees untouched controllers from the opening until every
//   button is released after the close (rex::ui::GameInputBlocked), so the + that closes it does not pause the game.
// - Up / Down choose, Left / Right (or the confirm button) change, L / R change tabs; the touch screen works too. On the
//   list's own row Left / Right turn the page, and the confirm button opens the list.
// - Settings the running game can take apply at once; the others (marked *) are written for the next start. The
//   player's file (blur.toml, or the test builds' renut.toml) is written when the menu closes, key by key: the rest of
//   the file is kept as it is.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <rex/ui/imgui_dialog.h>

#include "game_menu_apply_rule.h"  // port 1980
#include "game_menu_pages.h"  // port 1865

struct ImFont;
struct ImFontAtlas;
struct ImGuiIO;

namespace rex {
class Runtime;
namespace input {
class InputSystem;
}  // namespace input
namespace system {
class AchievementManager;
}  // namespace system
namespace ui {
class AchievementIconCache;
class ImmediateDrawer;
}  // namespace ui
}  // namespace rex

namespace blur {

// The menu's fonts (the console's own shared font at two sizes, on the Switch); from the app's OnConfigureFonts.
void AddGameMenuFonts(ImFontAtlas* atlas);

class GameMenuDialog : public rex::ui::ImGuiDialog {
 public:
  // The runtime and the immediate drawer are asked for when drawn: the dialogs are made before the runtime (the
  // console's first test showed "not loaded" for the achievements: the runtime given then was null).
  GameMenuDialog(rex::ui::ImGuiDrawer* drawer, std::filesystem::path config_path,
                 std::function<rex::Runtime*()> runtime, std::function<rex::ui::ImmediateDrawer*()> immediate_drawer);
  ~GameMenuDialog() override;

  // The F8 bind (the UI thread): opens the menu, or closes it when open.
  void Toggle();
  // nfsmw-nx (2026-12-27): the same window with the cheats' rows alone (SetGameMenuCheatRows). The UI thread. Closed as
  // the menu.
  void OpenCheats();
  bool WantsFrame() const override { return state_ != State::kClosed; }

  // One choice of a setting: its text, its value as the key takes it (SetFlagByName) and as the file writes it.
  struct Choice {
    std::string label, raw, toml;
  };
  struct Setting {
    std::string label, key, help;
    bool restart = false;          // * (read at start): written for the next start, not applied
    bool always_in_file = true;    // one of the player's file's keys; else written only when not the default
    bool apply_on_close = false;   // live, but taken when the menu closes
    bool heavy = false;            // port 1980: live, a heavy change (the render targets): at once, but of presses close together the last (HeavyChoices)
    std::vector<Choice> choices;
    int value = 0;                 // the choice shown (-1: a value of the file's that is none of them, `custom`)
    int running = 0;               // the choice the game runs with (a * setting's value at start)
    int default_choice = 0;
    std::string custom;            // the raw value when value is -1
    bool dirty = false;
    bool no_wrap = false;          // port 1247: Left at the first choice and Right at the last stay there (a long row of numbers)
    int page = -1;                 // port 1865: its page (game_menu_pages.h's MenuPage); -1: by its key. A game's hook may name one
    // nfsmw-nx (2026-12-19): a row with no key of its own (its key starts with '#'): each choice sets the next
    // presets[0].size rows to these raw values; the last choice (an empty list) is "custom" and shows those rows.
    std::vector<std::vector<std::string>> presets;
    bool hidden = false;                   // one of those rows, while a preset rules
    std::vector<std::string> choice_help;  // a help for each choice, in place of `help`
    // A row that does something in place of holding a key (SetGameMenuSavesRows): its text is `custom` (value -1).
    std::function<void(int step)> act;
    bool button = false;     // pressed with A alone: no arrows
    bool help_warn = false;  // its help in the warning's colour
  };

 protected:
  void OnDraw(ImGuiIO& io) override;

 public:
  // nfsmw-nx (2026-12-19): the menu's language row now (game_menu_text.h), for a game's own dialogs.
  int LanguageRow() const { return UiLanguage(); }

 private:
  static constexpr int kCheatTabs = 3;
  enum class State { kClosed, kOpening, kOpen, kClosing };

  void Open();
  void BeginClose();
  void LoadValues();
  void Change(Setting& s, int step);
  void Apply(Setting& s);
  void SyncPresets(std::vector<Setting>& rows, bool read);  // nfsmw-nx (2026-12-19): the preset rows
  void RefreshMusicText();                                  // and the music page's rows that act: their texts now
  void RefreshSaves();                                      // and the saves page's rows, made again when they must be
  void Save();
  bool AnyButtonDown() const;
  int UiLanguage() const;  // the player's language's row in game_menu_text.h
  void Relabel();          // the rows' texts again in the menu's language
  rex::system::AchievementManager* Achievements() const;
  rex::input::InputSystem* Input() const;  // port 1570: the game's controllers (null before the runtime)
  // Port 1865: the page shown, and its rows.
  int Page() const { return page_[tab_]; }
  bool PageShown(int page) const;      // it has rows (the achievements' three: always)
  std::vector<int> PagesOf(int tab) const;
  bool TabShown(int tab) const { return IsCheatTab(tab) == cheats_only_ && !PagesOf(tab).empty(); }
  void SettlePage();                   // the tab's first page with rows, when the one it had has none
  int FirstRow() const;                // port 2078: -1, the list's own row; 0 where the tab has one page (no list)
  void TurnPage(int step);             // the tab's next page that is shown, round its end
  void ShowRow(const Setting& s);      // its tab, its page and itself
  std::vector<Setting*> Rows();        // the page's rows (none for the achievements)
  int RowCount();
  Setting* Chosen();                   // the row chosen, or null (the list's own row, the achievements)

  void DrawTabs(float width);
  void DrawPageBar(float width);       // the list's own row
  void DrawPageList();                 // the list, open, over the page's rows
  void DrawSettingsRows(const std::vector<Setting*>& rows, bool controls);
  void DrawAchievements();
  void DrawFooter(float height);
  float FooterHeight(float width) const;
  float FooterKeysHeight() const;  // the footer with the buttons' line alone (the Achievements tab)

  std::filesystem::path config_path_;
  std::function<rex::Runtime*()> runtime_;
  std::function<rex::ui::ImmediateDrawer*()> immediate_drawer_;
  std::unique_ptr<rex::ui::AchievementIconCache> icons_;

  State state_ = State::kClosed;
  int tab_ = kTabGraphics;
  int page_[kMenuTabs] = {kPageResolution, kPagePlayer1, kPageGame, kPageMusic, kPageSaves, kPageSystem, kPageAll,
                          kPagePursuit, kPageCar, kPageCareer};  // each tab's page
  int row_[kMenuPages];  // each page's row chosen; -1: the list's own row (from the constructor; FirstRow)
  bool list_open_ = false;
  int list_row_ = 0;  // the page chosen in the open list (its place among the tab's)
  bool scroll_to_row_ = false;
  std::vector<Setting> settings_;
  std::vector<Setting> sticks_;  // port 1247: each stick's response
  double music_next_ = 0;         // nfsmw-nx (2026-12-19): when the music page asks again for what its rows say
  std::vector<Setting> saves_;    // SetGameMenuSavesRows (picture and music rows: in settings_, by their page)
  bool saves_stale_ = false;      // a row acted: made again before the next frame's input
  int saves_seen_ = -2;           // the row the last frame had (-2: another page)
  std::vector<Setting> controls_[4];
  std::vector<Setting> cheats_[kCheatTabs];  // SetGameMenuCheatRows: the shown one is made again several times a second
  double cheats_next_ = 0;
  bool cheats_only_ = false;      // opened by OpenCheats
  int tab_before_cheats_ = kTabGraphics;
  int cheat_tab_ = kTabPursuit;       // the last one shown
  bool loaded_ = false;
  float row_height_ = 0.0f;
  HeavyChoices heavy_;             // port 1980
  uint32_t draws_since_open_ = 0;  // port 436: the frames drawn since Open (the log's first and 120th)
};

// banjo-nx (2026-11-19; a handoff for the base): a game's own rows on the Settings tab. The hook gets the rows as the base makes them
// (each time they are made: the menu's language may have changed), the menu's language row (game_menu_text.h:
// 0 English ... 11 Chinese (Traditional)) and the player's file's name, and may change, add, remove or reorder rows.
// Set once, before the menu is first drawn (the app's OnCreateDialogs). None set: the base's rows.
using GameMenuRowsHook = void (*)(std::vector<GameMenuDialog::Setting>& settings, int language_row,
                                  const std::string& file);
void SetGameMenuRows(GameMenuRowsHook hook);
// nfsmw-nx (2026-12-19): a game's own Picture page, last of Graphics (NFSMW's motion blur, the yellow filter).
// The hook returns the page's name and fills its rows; none set: no such page.
using GameMenuPictureHook = std::string (*)(std::vector<GameMenuDialog::Setting>& rows, int language_row);
void SetGameMenuPictureRows(GameMenuPictureHook hook);
// and a tab of its own (NFSMW's music); shown is called twice a second while that tab is in view
void SetGameMenuMusicRows(GameMenuPictureHook hook, void (*shown)());
// nfsmw-nx (2026-12-27): the cheats' rows, never among the menu's tabs: OpenCheats shows them alone, in three tabs of
// their own (cheat_tab: 0 to 2). The hook returns that tab's name.
using GameMenuCheatHook = std::string (*)(std::vector<GameMenuDialog::Setting>& rows, int language_row, int cheat_tab);
void SetGameMenuCheatRows(GameMenuCheatHook hook);
// nfsmw-nx (2026-12-18): the characters of a game's own rows, for the menu's font (before AddGameMenuFonts).
void SetGameMenuExtraText(std::string text);
// nfsmw-nx (2026-12-19): the save copies' tab, right of Music. Its rows act by themselves and are made again after each
// one; the event says why.
enum class GameMenuSavesEvent { kRebuild, kOpened, kMoved };
using GameMenuSavesHook = std::string (*)(std::vector<GameMenuDialog::Setting>& rows, int language_row,
                                          GameMenuSavesEvent event);
void SetGameMenuSavesRows(GameMenuSavesHook hook);
// nfsmw-nx (2026-12-19): the menu's fonts and colours this frame, for a game's own dialogs, and one key of the player's
// file written as the menu writes its own (toml: the value as the file has it, quotes included).
struct GameMenuStyle {
  ImFont* font = nullptr;
  ImFont* small_font = nullptr;
  float font_size = 0, small_size = 0;
  ImVec4 back, text, dim, accent, accent_dark;
};
GameMenuStyle GameMenuLook(const ImGuiIO& io);
bool GameMenuWriteKey(const std::filesystem::path& config, const std::string& key, const std::string& toml);
// The menu's own text (game_menu_text.h's MenuText ids: On, Off, System ...) in the menu's language.
const char* GameMenuText(int id);
// The Settings tab's rows as the menu makes them in a language row (game hook included), for a check without the UI.
std::vector<GameMenuDialog::Setting> GameMenuSettingsRows(int language_row, const std::string& file);
// The value the menu shows for a row's key now (as the row's choices' raw values are written).
std::string GameMenuCurrentRaw(const GameMenuDialog::Setting& s);

}  // namespace blur
