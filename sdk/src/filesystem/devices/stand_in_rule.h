// Port 1477 (host code round, 2026-12-27): which files of a game folder stand for the game's NAME (NAME.lz4b, .opcm, .hevc, .xmo, .xmop and the
// packed two), as one table instead of one copy of the same question for each of the seven (HostPathEntry::Create, asked for every file
// of a full scan). The rows' order and the pairs that exclude each other are the old chain's: tools/tests/stand_in_rule_test.cpp holds
// the two against each other.
#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>

namespace rex::filesystem {

struct StandInRow {
  std::string_view suffix;  // of NAME's stand-in
  uint8_t extensions;       // how many extensions it is
  uint8_t kind;             // HostPathEntry::kIndex*
  uint8_t unless;           // not asked when the name matched one of these rows (a bit each)
  const char* what;         // for the log
};
inline constexpr StandInRow kStandInRows[] = {
    {".hevc.lz4b", 2, 16, 0, "packed .hevc movie"},   // rr6-nx (2026-11-21): a .hevc movie stored as ZXC blocks
    {".xmop.lz4b", 2, 4, 0, "packed .xmop package"},  // sasrt-nx (2026-11-21)
    {".lz4b", 1, 1, 0b11, ".lz4b file"},              // rr6-nx (2026-11-10): rex/filesystem/lz4_blocks.h
    {".xmo", 1, 2, 0, ".xmo file"},                   // culdcept-nx (2026-11-20): rex/filesystem/xmo.h, an XMA file whose frames are Opus
    {".xmop", 1, 4, 0b1000, ".xmop file"},            // sasrt-nx (2026-11-21): a Wwise package whose XMA2 sounds are Opus
    {".opcm", 1, 8, 0, ".opcm file"},                 // rr6-nx (2026-11-21): rex/filesystem/opus_pcm.h, the music as Opus
    {".hevc", 1, 16, 0, ".hevc movie"},               // rr6-nx (2026-11-21): rex/filesystem/sfd_hevc.h, a movie as H.265
};

struct StandIn {
  uint8_t kinds = 0;  // the kIndex* flags
  uint64_t size = 0;  // of the file it stands for
};

// `name` ends with `suffix` (lower case) in any case, and is longer.
constexpr bool HasStandInSuffix(std::string_view name, std::string_view suffix) {
  if (name.size() <= suffix.size()) return false;
  for (size_t i = 0, from = name.size() - suffix.size(); i < suffix.size(); ++i) {
    char c = name[from + i];
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    if (c != suffix[i]) return false;
  }
  return true;
}

// What `name` stands for; its suffix is taken off for each row that `is(row index, &size)` accepts (no plain NAME next to it, and the file is
// what its suffix says).
template <typename Is>
constexpr StandIn FindStandIn(std::string& name, Is&& is) {
  StandIn r;
  uint32_t matched = 0;
  bool packed = false;  // a packed movie or package keeps its size, whatever else its name says
  for (uint32_t i = 0; i < std::size(kStandInRows); ++i) {
    const StandInRow& row = kStandInRows[i];
    if ((matched & row.unless) != 0 || !HasStandInSuffix(name, row.suffix)) continue;
    matched |= 1u << i;
    uint64_t size = 0;
    if (!is(i, &size)) continue;
    name.resize(name.size() - row.suffix.size());
    r.kinds |= row.kind;
    if (row.extensions == 2) packed = true, r.size = size;
    if (!packed) r.size = size;
  }
  return r;
}

}  // namespace rex::filesystem
