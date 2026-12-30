// Port 1950: rex/filesystem/mods.h.
#include <rex/filesystem/mods.h>

#include <cstdio>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <rex/cold_sort.h>
#include <rex/cvar.h>
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/devices/host_path_entry.h>
#include <rex/logging.h>
#include <rex/string.h>

#include "devices/stand_in_rule.h"
#include "name_match.h"

REXCVAR_DEFINE_STRING(mods_off, "", "Filesystem",
                      "Mods left out: the names of their folders in the mods folder, with | between them, for example \"Old textures|Test\". "
                      "(A folder whose name ends with .off is left out too.) Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::filesystem::mods {
namespace {

constexpr size_t kMostParts = 32;      // folders in folders (a link that leads back into itself ends here)
constexpr size_t kMostFiles = 100000;  // of all mods together
constexpr size_t kMostNotesInLog = 20;  // a mod; the rest in mods.log alone

PlacedHook g_placed_hook = nullptr;

bool IsFolder(const Entry* entry) { return entry && (entry->attributes() & kFileAttributeDirectory); }

// What lies in a folder, in the order of the names.
struct Listed {
  std::string name;
  FileInfo info;
};
[[gnu::cold]] std::vector<Listed> ListInOrder(const std::filesystem::path& folder) {
  std::vector<Listed> list;
  for (FileInfo& info : ListFilesQuick(folder)) {
    std::string name = rex::path_to_utf8(info.name);
    if (!IsLitter(name)) list.push_back({std::move(name), std::move(info)});
  }
  rex::ColdSortWhole(list.begin(), list.end(), [](const Listed& a, const Listed& b) { return CompareNames(a.name, b.name) < 0; });
  return list;
}

// A file with that name alone, wherever it lies in the game.
struct Loose {
  uint32_t count = 0;
  std::string path;
};
[[gnu::cold]] void LookForNames(const Entry& folder, std::unordered_map<std::string, Loose>& names) {
  for (const auto& child : folder.children()) {
    if (IsFolder(child.get())) {
      LookForNames(*child, names);
    } else if (const auto it = names.find(Folded(child->name())); it != names.end() && it->second.count++ == 0) {
      it->second.path = child->path();
    }
  }
}

enum class Put : uint8_t { kNo, kReplaced, kAdded };

// Folders on the way are made in the tree where there are none (not on the card).
[[gnu::cold]] Put PutEntry(HostPathDevice& device, HostPathEntry& root, std::string_view path, const std::filesystem::path& host, const FileInfo& info) {
  HostPathEntry* folder = &root;
  std::string_view name = path;
  for (size_t end; (end = name.find('\\')) != std::string_view::npos; name.remove_prefix(end + 1)) {
    const std::string_view part = name.substr(0, end);
    Entry* const next = folder->GetChild(part);
    if (next && !IsFolder(next)) return Put::kNo;
    folder = next ? static_cast<HostPathEntry*>(next) : folder->AddFolder(part);
  }
  const Entry* const old = folder->GetChild(name);
  if (name.empty() || IsFolder(old)) return Put::kNo;
  std::unique_ptr<HostPathEntry> entry(HostPathEntry::Create(&device, folder, host, info, nullptr, /*overrides=*/false));
  if (!SameName(entry->name(), name)) return Put::kNo;  // (NAME.lz4b that is none, or that has a plain NAME beside it)
  if (!info.write_timestamp) entry->MarkTimesPending();
  const bool replaced = old != nullptr;
  folder->PutChild(std::move(entry));
  return replaced ? Put::kReplaced : Put::kAdded;
}

[[gnu::cold]] std::string Readable(const std::vector<std::string>& parts) {
  std::string s;
  for (const std::string& part : parts) (s += s.empty() ? "" : "/") += part;
  return s;
}

[[gnu::cold]] bool SameText(const std::filesystem::path& path, const std::string& text) {
  FileInfo info{};
  if (!GetInfo(path, &info) || info.total_size != text.size()) return false;
  FILE* const file = OpenFile(path, "rb");
  if (!file) return false;
  std::string there(text.size(), '\0');
  const bool same = std::fread(there.data(), 1, there.size(), file) == there.size() && there == text;
  std::fclose(file);
  return same;
}

}  // namespace

void SetPlacedHook(PlacedHook hook) { g_placed_hook = hook; }

bool PutFile(HostPathDevice& device, std::string_view path, const std::filesystem::path& host_file) {
  Entry* const root = device.is_read_only() ? device.ResolvePath("") : nullptr;
  const size_t slash = path.rfind('\\');
  FileInfo info{};
  return root && !IsProgram(slash == std::string_view::npos ? path : path.substr(slash + 1)) && GetInfo(host_file, &info) &&
         info.type == FileInfo::Type::kFile &&
         // (the file keeps its own name on the card; in the game it has the path's)
         [&] {
           info.name = rex::to_path(slash == std::string_view::npos ? path : path.substr(slash + 1));
           return PutEntry(device, *static_cast<HostPathEntry*>(root), path, host_file, info) != Put::kNo;
         }();
}

ModSet::ModSet() = default;
ModSet::~ModSet() = default;

std::unique_ptr<ModSet> ModSet::Find(const std::filesystem::path& folder) {
  std::error_code ec;
  if (folder.empty() || !std::filesystem::is_directory(folder, ec) || ec) return nullptr;
  auto set = std::make_unique<ModSet>();
  set->folder_ = folder;
  const std::string off = REXCVAR_GET(mods_off);
  for (Listed& there : ListInOrder(folder)) {
    const Kind kind = KindOf(there.name, there.info.type == FileInfo::Type::kDirectory, off);
    if (kind == Kind::kOther) continue;
    Mod& mod = set->mods_.emplace_back();
    mod.name = std::move(there.name);
    mod.kind = kind;
  }
  if (set->mods_.empty()) return nullptr;
  size_t files = 0;
  for (Mod& mod : set->mods_) {
    if (mod.kind == Kind::kPacked) {
      mod.notes.push_back("still packed: unpack it into a folder here");
    } else if (mod.kind == Kind::kMod) {
      std::vector<std::string> parts;
      set->List(mod, folder / rex::to_path(mod.name), parts);
      if (files + mod.files.size() > kMostFiles) {
        mod.notes.push_back(fmt::format("left out: more than {} files in the mods folder", kMostFiles));
        mod.files.clear();
      }
      files += mod.files.size();
    }
  }
  return set;
}

void ModSet::List(Mod& mod, const std::filesystem::path& folder, std::vector<std::string>& parts) {
  for (auto& [name, info] : ListInOrder(folder)) {
    if (mod.files.size() > kMostFiles) return;
    const bool is_folder = info.type == FileInfo::Type::kDirectory;
    if (!is_folder) FindStandIn(name, [](uint32_t, uint64_t*) { return true; });  // the name it would stand for
    parts.push_back(name);
    if (IsProgram(name)) {
      mod.notes.push_back(Readable(parts) + ": not used: the game's program is built into this port and cannot be changed by a mod");
    } else if (!is_folder) {
      File& file = mod.files.emplace_back();
      file.host = folder / info.name;
      file.parts = parts;
      file.info = std::move(info);
    } else if (parts.size() < kMostParts) {
      List(mod, folder / info.name, parts);
    }
    parts.pop_back();
  }
}

void ModSet::PutInto(HostPathDevice& device, HostPathEntry& root, bool update) {
  if (!device.is_read_only()) {
    for (Mod& mod : mods_) {
      if (!mod.files.empty()) mod.notes.push_back("not used while the game may write to its own folder (allow_game_relative_writes)");
    }
    return;
  }
  // (once: the game's folder and the title update's both come here)
  const auto note = [](Mod& mod, std::string text) {
    for (const std::string& there : mod.notes) {
      if (there == text) return;
    }
    mod.notes.push_back(std::move(text));
  };
  const auto is_file = [&](const std::string& path) {
    const Entry* const entry = root.ResolvePath(path);
    return entry && !IsFolder(entry);
  };
  const auto is_folder = [&](const std::string& path) { return IsFolder(root.ResolvePath(path)); };

  // Where each file belongs, by the game's own files: a mod is not looked up in what another one added.
  std::vector<std::vector<Place>> places(mods_.size());
  std::unordered_map<std::string, Loose> names;
  for (size_t m = 0; m < mods_.size(); ++m) {
    for (const File& file : mods_[m].files) {
      const Place& place = places[m].emplace_back(FindPlace(file.parts, is_file, is_folder));
      if (place.fit == Fit::kName) names.try_emplace(Folded(place.path));
    }
  }
  if (!names.empty()) LookForNames(root, names);

  std::vector<std::string> placed;
  std::unordered_map<std::string, size_t> owner;  // a path in the game, folded: the mod whose file is there
  for (size_t m = 0; m < mods_.size(); ++m) {
    Mod& mod = mods_[m];
    std::unordered_map<std::string, size_t> chosen;  // a path, folded: which of the mod's files
    for (size_t f = 0; f < mod.files.size(); ++f) {
      Place& place = places[m][f];
      File& file = mod.files[f];
      if (place.fit == Fit::kName) {
        const Loose& loose = names[Folded(place.path)];
        if (loose.count > 1) {
          note(mod, fmt::format("{}: the game has {} files of this name: put it into the folder it has in the game", Readable(file.parts), loose.count));
          file.used = true;  // (said)
        }
        if (loose.count != 1) continue;
        place.path = loose.path;
      } else if (place.fit == Fit::kNew && update) {
        continue;
      }
      file.used = true;
      const auto [it, first] = chosen.try_emplace(Folded(place.path), f);
      if (first) continue;
      const size_t other = it->second;
      const bool meant = IsMeant(places[m][other].fit, places[m][other].dropped, place.fit, place.dropped);
      note(mod, fmt::format("{} is not used: {} is for the same file of the game", Readable(mod.files[meant ? other : f].parts),
                            Readable(mod.files[meant ? f : other].parts)));
      if (meant) it->second = f;
    }
    for (size_t f = 0; f < mod.files.size(); ++f) {
      const Place& place = places[m][f];
      const auto it = chosen.find(Folded(place.path));
      if (it == chosen.end() || it->second != f) continue;
      const File& file = mod.files[f];
      const Put put = PutEntry(device, root, place.path, file.host, file.info);
      if (put == Put::kNo) {
        note(mod, Readable(file.parts) + " could not be put in place of " + place.path);
        continue;
      }
      const auto [at, first] = owner.try_emplace(it->first, m);
      if (first) {
        placed.push_back(place.path);
      } else {
        if (!update) ++mods_[at->second].taken_over;
        at->second = m;
      }
      ++(update ? mod.in_update : put == Put::kReplaced ? mod.replaced : mod.added);
      mod.places.push_back(fmt::format("{} {}{} <- {}", put == Put::kReplaced ? "=" : "+", update ? "(title update) " : "", place.path, Readable(file.parts)));
    }
  }
  if (placed.empty()) return;
  in_use_ = true;
  if (g_placed_hook) g_placed_hook(device, placed);
}

void ModSet::Report() const {
  std::string text = fmt::format("{} found, in the order they are loaded: of two mods with the same file the later one is used.\n"
                                 "= a file of the game's replaced, + a file the game did not have\n",
                                 mods_.size());
  for (const Mod& mod : mods_) {
    std::string line = mod.name + ": ";
    std::vector<std::string> notes = mod.notes;
    if (mod.kind == Kind::kOff) {
      line += "switched off";
    } else if (mod.kind == Kind::kPacked) {
      line += "not used";
    } else {
      size_t unused = 0;
      for (const File& file : mod.files) {
        if (file.used || IsDocument(file.parts.back())) continue;
        ++unused;
        notes.push_back(Readable(file.parts) + ": the game has no such file, and no such folder to put it in");
      }
      line += fmt::format("{} replaced, {} added", mod.replaced, mod.added);
      if (mod.taken_over) line += fmt::format(", {} of them replaced again by a mod further down", mod.taken_over);
      if (mod.in_update) line += fmt::format(", {} in the title update", mod.in_update);
      if (unused) line += fmt::format(", {} not used", unused);
    }
    REXFS_INFO("mods: {}", line);
    for (size_t i = 0; i < notes.size() && i < kMostNotesInLog; ++i) REXFS_WARN("mods: {}: {}", mod.name, notes[i]);
    if (notes.size() > kMostNotesInLog) REXFS_WARN("mods: {}: {} more notes in mods.log", mod.name, notes.size() - kMostNotesInLog);
    text += "\n" + line + "\n";
    for (const std::string& note : notes) text += "  ! " + note + "\n";
    for (const std::string& place : mod.places) text += "  " + place + "\n";
  }
  const std::filesystem::path path = folder_ / "mods.log";
  if (SameText(path, text)) return;
  FILE* const file = OpenFile(path, "wb");
  if (!file || std::fwrite(text.data(), 1, text.size(), file) != text.size()) REXFS_WARN("mods: {} could not be written", rex::path_to_utf8(path));
  if (file) std::fclose(file);
}

}  // namespace rex::filesystem::mods
