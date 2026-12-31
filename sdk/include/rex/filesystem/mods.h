// Port 1950 (the idea is svr2007-nx 1.1.0's, seaman-271, 2026-12-27, and nefariousjosiah's WWE-SVR2007-RECOMP's; written anew for every
// game): the mods folder. "mods" beside the program (mods_folder): each folder in it is a mod, whose files stand in front of the game's
// own; nothing in the game's folder is changed. Without that folder nothing here runs but one look for it at the start.
//
// How: the game's files are a tree of entries made at the start (HostPathDevice). A mod's file takes the place of the entry it replaces, or
// gets one of its own where the game has none. So whatever the game does with a name (opening it, asking its size, listing its folder,
// opening it below a folder's handle) sees the mod's file, and a frame runs no other code than without mods. The files packed by an
// installer (NAME.lz4b, .xmo, ...) are NAME in that tree and are replaced like any other; a mod's own may be packed that way too.
//
// mods_rule.h has the rules: which mod goes first, and where a file belongs. docs/mods.md is written for players and porters.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <rex/filesystem.h>
#include <rex/filesystem/mods_rule.h>

namespace rex::filesystem {

class HostPathDevice;
class HostPathEntry;

namespace mods {

class ModSet {
 public:
  ModSet();
  ~ModSet();

  // The mods in `folder`, in the order they are loaded in, and their files. Null: none, switched off or not (nothing was logged).
  [[gnu::cold]] static std::unique_ptr<ModSet> Find(const std::filesystem::path& folder);

  // Puts the mods' files into `device`'s tree, which must be whole and not in use yet. `update`: it is the title update's folder, where
  // files are replaced and none added. Nothing on a device the game may write to: a write would go to the player's own files.
  [[gnu::cold]] void PutInto(HostPathDevice& device, HostPathEntry& root, bool update);
  bool in_use() const { return in_use_; }  // a file of a mod's is in place

  // What became of each mod: in the log, and with every file in mods.log in the mods folder (written only when it says something else).
  [[gnu::cold]] void Report() const;

 private:
  struct File {
    std::filesystem::path host;
    std::vector<std::string> parts;  // its path in the mod's folder; the last one as the game would name it (NAME of NAME.lz4b)
    FileInfo info{};
    bool used = false;  // it is in a tree, or a better one of the same mod is
  };
  struct Mod {
    std::string name;
    Kind kind = Kind::kMod;
    std::vector<File> files;
    uint32_t replaced = 0, added = 0, taken_over = 0;  // in the game's folder; taken_over: of these, by a mod further down
    uint32_t in_update = 0;                            // replaced in the title update's
    std::vector<std::string> notes, places;            // what went wrong; "path <- file" for each one in use
  };

  [[gnu::cold]] void List(Mod& mod, const std::filesystem::path& folder, std::vector<std::string>& parts);

  std::filesystem::path folder_;
  std::vector<Mod> mods_;
  bool in_use_ = false;
};

// For a port whose game keeps an index of its files in another file (say, the tables of contents of its archives in one list): a mod that
// brings such a file needs the index made again. Set before the game's files are mounted; called once, when mods have put files in place
// (their paths in the game, '\' between them). PutFile puts `host_file` there as the game's `path`; false: not on this device, or it is
// the program, a folder, or no file.
using PlacedHook = void (*)(HostPathDevice& device, const std::vector<std::string>& placed);
void SetPlacedHook(PlacedHook hook);
[[gnu::cold]] bool PutFile(HostPathDevice& device, std::string_view path, const std::filesystem::path& host_file);

}  // namespace mods
}  // namespace rex::filesystem
