// renut-ultimate (2026-12-13, game-code idea 206): a trace of a game's memory accesses (a PC census build, logs/miss_trace.go;
// app/src/cpu/miss_census.h) run through the timing model of the Switch's caches again, with any set of prefetch rules: how
// many cycles each thread would take. A second a set and a core, so tools/prefetch_tune.py can try thousands.
//
//   clang++ -std=c++23 -O3 -Iapp/src -Isdk/include tools/miss_replay.cpp -o miss_replay.exe
//   miss_replay TRACE.bin [TRACE.bin ...] --sets SETS [--ways 6] [--memory 160] [--l2 21] [--window 16] [--snoop 40] [--fills 10] [--far 8] [--warm 0.4] [--jobs 16] [--loads SITE,SITE,...] [--drop THREAD,...] [--no-trail THREAD,...] [--far-mode 0|1|2]
//       a line a set: name, all cycles, the lines from the memory, and each thread's: cycles, those it waited for loads, for prefetches, its prefetches
//   miss_replay TRACE.bin [TRACE.bin ...] --sets SETS --census SITES OUT           the first set's waits, as the live census writes them
//       (--census-threads THREAD,...: these threads' only)
//   in --serve also "mine|WAITS|OUT": WAITS names sites that wait (a number each); OUT gets what told their addresses beforehand:
//       "<waiting site> <earlier site> a|v <distance> <of 1000 waits> <accesses earlier>" (a: from its address, v: from the word it got)
//       "mine|WAITS|OUT|HOPS" (port 1557): also what leads there through up to HOPS (3) pointers: "<waiting site> <earlier site> array:8|via:8:20|path2:8:0:20|path3:... <offset> ..."
//   miss_replay TRACE.bin [TRACE.bin ...] --serve        the traces stay loaded: sets on the standard input, then a line "go" (their
//       lines, then "done") or "census|SITES|OUT" (the first set's), again and again (tools/prefetch_tune.py)
//
// SETS: "set NAME" and then its rules, a line each, as app/src/cpu/hot/prefetch_ahead.txt has them but with the site's number of
// the trace for the address: "<site> lines 64 128f", "<site> ahead 128", "<site> list <link> ...", "<site> array <step> ...", "<site> via <step> <field> ...", "<site> path2 <step> <f1> <f2> ...", path3,
// "<site> log <visits> <bits> ..." (what came that many visits later the last time), "<site> logat ..." (the same of the addresses themselves),
// "<site> rel <step> ..." (pgr4-nx: a word that is added to a base before it is an address: --rel FILE says where that address is used),
// "<site> fan <off> ..." (port 787: the pointer the load got goes into the trail, and the helper asks for these places behind it),
// "<site> trail" (port 779: the load writes its line into its thread's trail, and a helper on another core, which
// has the trail of the round before, asks for what comes next into the shared L2: --trail-ahead 1024 --trail-delay 40000 --trail-cost 3 --trail-fills 10).
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <map>
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

#include "cpu/miss_model.h"
#include "rex/trail.h"

using namespace renut::miss;

struct Access {
  uint32_t ea, value, what;  // what: the site (20 bits), 1 << 20 a store, 2 << 20 the game's own prefetch, the thread << 24
};
struct Rule {
  enum Kind { kLines, kAhead, kTrail, kFan, kList, kLog, kLogAt, kArray, kVia, kRel } kind;  // kVia: path2 and path3 too, with more fields
  int step = 0;
  std::vector<int> fields;
  int bits = 0;       // kLog, kLogAt: of its 2^bits words (step: how many visits ahead)
  int place = 0;      // in its set
  std::vector<std::pair<int, bool>> off;  // the offset, into the L2 only
};
// Where a look-ahead follows a guess (tools/prefetch_ahead.py, rex_pf_object_).
static bool Object(uint32_t p) { return p - 0xA0000000u < 0x5FD00000u && (p & 3) == 0; }
// Port 799: each site's own work before its access (sixteenths of a cycle) and its instructions, from a core table: lines
// "SITE SIXTEENTHS INSTRUCTIONS" (--core-table for every set, or a set's own line "core FILE").
struct CoreTable {
  std::vector<uint32_t> c16, insts;
};
static bool LoadCore(const char* path, CoreTable& t) {
  std::FILE* f = std::fopen(path, "r");
  if (!f) return false;
  unsigned s, c, n;
  while (std::fscanf(f, "%u %u %u", &s, &c, &n) == 3) {
    if (s > 0xFFFFFu) continue;  // a site number of the trace has 20 bits
    if (s >= t.c16.size()) t.c16.resize(s + 1), t.insts.resize(s + 1);
    t.c16[s] = c, t.insts[s] = n;
  }
  std::fclose(f);
  return true;
}

struct Set {
  std::string name;
  std::vector<std::pair<uint32_t, Rule>> rules;
  std::shared_ptr<const CoreTable> core;  // its own core table ("core FILE"), else the global one
};

// What a 32-bit word held at a moment of the trace, from the loads of it (the next one, or else the last one before).
struct Values {
  struct At {
    uint32_t ea, when, value;
    bool operator<(const At& o) const { return ea != o.ea ? ea < o.ea : when < o.when; }
  };
  std::vector<At> at;
  void Build(const std::vector<Access>& t) {
    at.reserve(t.size() / 3);
    for (size_t i = 0; i < t.size(); ++i)
      if (t[i].value) at.push_back({t[i].ea, uint32_t(i), t[i].value});
    std::sort(at.begin(), at.end());
  }
  uint32_t Get(uint32_t ea, uint32_t when) const {
    auto i = std::lower_bound(at.begin(), at.end(), At{ea, when, 0});
    if (i != at.end() && i->ea == ea) return i->value;
    if (i != at.begin() && (i - 1)->ea == ea) return (i - 1)->value;
    return 0;
  }
  // Whether it held `value` then, as far as its loads say: the last one before or the next one got it.
  bool Held(uint32_t ea, uint32_t when, uint32_t value) const {
    const auto i = std::lower_bound(at.begin(), at.end(), At{ea, when, 0});
    return (i != at.end() && i->ea == ea && i->value == value) || (i != at.begin() && (i - 1)->ea == ea && (i - 1)->value == value);
  }
};

// The census's counts of one site (only with --census).
struct Line {
  uint16_t off = 0xFFFF;
  uint32_t by = 0;
  uint64_t misses = 0, lead = 0;
};
struct Site {
  uint64_t n = 0, l1 = 0, l2 = 0, trips = 0, stall = 0, regular = 0, gap = 0, gaps = 0, value_regular = 0, chained = 0, behind = 0;
  uint32_t last_ea = 0, last_when = 0, last_value = 0, link = 0, value_old = 0;
  int32_t step = 0, usual = 0, value_step = 0;  // usual: the distance between two visits that most had
  uint32_t usual_votes = 0;
  uint32_t parent = 0, parent_off = 0, parent_votes = 0, parent_tries = 0, parent_hits = 0;
  Line lines[32];
};
struct Tag {
  uint32_t site = 0;
  Pointers<uint32_t>::Source from{};
};
struct GuestThread {
  Thread<Tag> time;
  Pointers<uint32_t> pointers;
};

static void Count(Site& s, const Pointers<uint32_t>::Source& from, uint32_t by) {
  Line* low = &s.lines[0];
  for (Line& q : s.lines) {
    if (q.off == from.off && q.by == by) {
      ++q.misses;
      q.lead += from.lead;
      return;
    }
    if (q.misses < low->misses) low = &q;
  }
  *low = {uint16_t(from.off), by, low->misses + 1, from.lead * (low->misses + 1)};
}

// Lines another thread wrote last: the line is in that core's L1 and has to come from there (--snoop: what that takes more
// than an L2 hit). By line, the latest of those that share a place.
static uint64_t g_snoop = 40;
struct Writers {
  struct At {
    uint32_t line = 0xFFFFFFFFu;
    uint8_t thread = 0;
  };
  std::vector<At> at = std::vector<At>(1 << 18);
  At& Of(uint32_t line) { return at[(line * 0x9E3779B1u) >> 14]; }
};

struct Result {
  uint64_t fetched = 0, accesses[256]{}, cycles[256]{}, waited[256]{}, prefetch_waited[256]{}, prefetches[256]{};
};

// pgr4-nx (2026-12-13): what told the address of a wait beforehand. Each thread's
// last accesses are kept; at a wait of one of the asked sites the distance from each of them to the missing address is counted,
// from its own address and from the word it loaded. A distance that comes again and again is a rule: "ahead" or "lines" at that
// earlier place, in another function as a rule, where the object was touched or its pointer read long before.
// Port 1557 (memory round 3, 2026-12-27): and what leads to the line through one, two or three pointers in memory. From the missing address back: which words held a pointer
// to just in front of it, which held one to just in front of those, and so on; where an earlier access (or the word it loaded) lies just in front of the last of them, that
// place can follow the pointers itself: the rules array, via, path2 and path3. What the words held is taken from the recording, at that moment.
struct Mine {
  static constexpr uint32_t kReach = 256, kField = 128, kChains = 64;  // bytes behind a pointer, at the end and on the way; waits looked at a site and trace
  using Chain = std::array<uint32_t, 7>;                               // the earlier site, from its word or not, hops, distance, up to two fields on the way, the offset at the end
  struct Seen {
    uint32_t count = 0;
    uint64_t lead = 0;
  };
  struct Wait {
    uint32_t n = 0, samples = 0, all = 0;  // this trace's waits and samples; all traces' samples
    uint32_t followed = 0, all_followed = 0;  // the same, those whose pointers were looked for
    std::map<Chain, Seen> chains;
    std::unordered_map<uint64_t, Seen> by;  // the earlier site (20 bits), which kind, the distance
  };
  static constexpr uint32_t kBack = 1024, kSamples = 384;
  std::unordered_map<uint32_t, Wait> waits;
  struct Ring {
    std::vector<uint32_t> ea = std::vector<uint32_t>(kBack), value = std::vector<uint32_t>(kBack), site = std::vector<uint32_t>(kBack);
    uint32_t n = 0;
  };
  std::unique_ptr<Ring> rings[256];
  std::vector<uint32_t> mark;  // by site: the last wait that met it, so only its latest access counts
  uint32_t stamp = 0;
  uint32_t hops = 0;
  const Values* values = nullptr;
  std::vector<std::pair<uint32_t, uint32_t>> held;  // (a pointer, where it stood), sorted

  void Start(const Values& v) {  // a trace begins
    for (auto& q : rings) q.reset();
    for (auto& [site, w] : waits) w.n = w.samples = w.followed = 0;  // each trace its share
    values = &v;
    held.clear();
    if (!hops) return;
    for (const Values::At& x : v.at)
      if (Object(x.value) && !(x.ea & 3)) held.push_back({x.value, x.ea});
    std::sort(held.begin(), held.end());
    held.erase(std::unique(held.begin(), held.end()), held.end());
  }
  // Every word that held a pointer to one of the `reach` bytes up to `ea` at that moment.
  template <class F>
  void Holders(uint32_t ea, uint32_t reach, uint32_t when, uint32_t most, F&& fn) const {
    auto it = std::lower_bound(held.begin(), held.end(), std::pair<uint32_t, uint32_t>{ea - (reach - 1), 0});
    for (uint32_t k = 0; it != held.end() && it->first <= ea && k < most; ++it, ++k)
      if (values->Held(it->second, when, it->first)) fn(it->first, it->second);
  }
  void Follow(Wait& w, const Ring& r, uint32_t ea, uint32_t when) {
    ++w.followed, ++w.all_followed;
    struct Base {
      uint32_t site, word, at, back;
    };
    std::unordered_map<uint32_t, std::vector<Base>> near;  // the earlier places, each site's latest, by their 256 bytes
    ++stamp;
    for (uint32_t back = 1; back <= std::min(r.n, kBack); ++back) {
      const uint32_t k = (r.n - back) & (kBack - 1), from = r.site[k];
      if (from >= mark.size()) mark.resize(from + 4096);
      if (mark[from] == stamp) continue;
      mark[from] = stamp;
      if (back < 24) continue;  // too late to follow a pointer and help
      near[r.ea[k] >> 8].push_back({from, 0, r.ea[k], back});
      if (Object(r.value[k])) near[r.value[k] >> 8].push_back({from, 1, r.value[k], back});
    }
    std::set<Chain> once;
    const auto Told = [&](uint32_t at, uint32_t hop, uint32_t f1, uint32_t f2, uint32_t off) {
      for (uint32_t block = (at >> 8) - 1; block != (at >> 8) + 2; ++block) {
        const auto it = near.find(block);
        if (it == near.end()) continue;
        for (const Base& b : it->second) {
          const int32_t d = int32_t(at - b.at);
          if (d <= -int32_t(kReach) || d >= int32_t(kReach)) continue;
          const Chain c{b.site, b.word, hop, uint32_t(d), f1, f2, off};
          if (!once.insert(c).second) continue;
          Seen& s = w.chains[c];
          ++s.count;
          s.lead += b.back;
        }
      }
    };
    Holders(ea, kReach, when, 512, [&](uint32_t p, uint32_t a) {
      Told(a, 1, 0, 0, ea - p);
      if (hops > 1) Holders(a, kField, when, 64, [&](uint32_t p2, uint32_t a2) {
        Told(a2, 2, a - p2, 0, ea - p);
        if (hops > 2) Holders(a2, kField, when, 24, [&](uint32_t p3, uint32_t a3) { Told(a3, 3, a2 - p3, a - p2, ea - p); });
      });
    });
    if (w.chains.size() > 200000) std::erase_if(w.chains, [&](const auto& x) { return x.second.count * 10 < w.all_followed; });
  }

  void Access(uint32_t th, uint32_t site, uint32_t ea, uint32_t value) {
    if (!rings[th]) rings[th] = std::make_unique<Ring>();
    Ring& r = *rings[th];
    const uint32_t k = r.n++ & (kBack - 1);
    r.ea[k] = ea, r.value[k] = value, r.site[k] = site;
  }
  void Late(uint32_t th, uint32_t site, uint32_t ea, uint32_t when) {
    const auto it = waits.find(site);
    if (it == waits.end() || !rings[th]) return;
    Wait& w = it->second;
    if (w.samples >= kSamples || (w.n++ & 3) != 0) return;  // every fourth, so the samples are not all of one moment
    ++w.samples;
    ++w.all;
    ++stamp;
    const Ring& r = *rings[th];
    if (hops && w.followed < kChains) Follow(w, r, ea, when), ++stamp;
    for (uint32_t back = 1; back <= std::min(r.n, kBack); ++back) {
      const uint32_t k = (r.n - back) & (kBack - 1), from = r.site[k];
      if (from >= mark.size()) mark.resize(from + 4096);
      if (mark[from] == stamp) continue;
      mark[from] = stamp;
      if (back < 12) continue;  // too late to help
      const auto Add = [&](uint32_t at, uint64_t kind) {
        const int32_t d = int32_t(ea - at);
        if (d <= -65000 || d >= 65000) return;
        Seen& s = w.by[uint64_t(from) << 32 | kind << 31 | uint32_t(d + 65536)];
        ++s.count;
        s.lead += back;
      };
      Add(r.ea[k], 0);
      if (r.value[k] >= 0x10000u) Add(r.value[k], 1);
    }
    if ((w.all & 31) == 0) std::erase_if(w.by, [&](const auto& x) { return x.second.count * 12 < w.all; });
  }
};

static bool g_uncounted[256];          // port 1556: threads that run but are not in the census (--census-threads names the others)
static bool g_drop[256];               // threads left out (--drop): those that never wait, for a faster search
// --no-trail T,T,...: threads the helper does not follow (the console's follows the two busiest, memory_trail_threads, and its
// judge stops one whose asks do not pay): their trail rules write nothing and cost nothing (a null pointer tested, as there).
static bool g_no_trail[256];
// --far-mode N: a rule's far offsets (the L2 only, pldl2keep on the Switch): 0 into the L2 (as before), 1 dropped (the instruction's cost
// only: the A57 may not act on them), 2 into the L1 as the near ones.
static int g_far_mode = 0;
static std::vector<uint8_t> g_loads;  // by site: a store that is a load now (--loads: tools/silent_stores.py's)

// pgr4-nx (2026-12-13): the words that are no pointers but
// become one when a base is added (Project Gotham Racing 4's audio graph: each node's inputs are offsets into its block). --rel:
// a line each, "<site of the word's load> <site of the first access through the sum> <its displacement> <the word's shift>"
// (tools/prefetch_ahead.py, relative). The game has the base in a register when it loads the word; here it comes from the
// address the access has.
struct Relative {
  uint32_t use = 0;
  int disp = 0, shift = 0;
};
static std::vector<Relative> g_relative;              // by the word's site
static std::vector<std::vector<uint32_t>> g_used_by;  // by the access's site: the words'

// Port 779, the trail (sdk/include/rex/trail.h, whose own Follower runs here): the game's thread writes an entry at each visit of a
// `trail` load, and the helper on another core sees it trail_delay cycles later and asks for what came next the last time.
static uint32_t g_trail_ahead = 1500, g_trail_lines = 2000, g_trail_near = 32, g_trail_fills = 6, g_trail_delay = 40000, g_trail_cost = 3;
static bool g_trail_show = false;
// Port 799: a thread's own work between accesses, in sixteenths of a cycle (--core THREAD:N; 0: kCore16, --core-all N).
static uint32_t g_core16[256] = {};
// Port 799: each site's own work before it (sixteenths of a cycle) and instructions, from the build's machine code (--core-table).
static CoreTable g_core_table;  // --core-table
// Port 799: the sites of functions the console runs as hand-written natives (--native-sites FILE: a site number a line). The trace has
// the original's loads one after another; a native loads the same lines in bulk, so its misses overlap: a late one costs 1/N of its
// wait (--native-mlp N, 1: as before).
static std::vector<bool> g_native_site;
static uint32_t g_native_mlp = 1;
// renut-ultimate (2026-12-15): the share of each recording, its end, that runs before it without being counted (--warm). A recording has a few frames
// (Beautiful Katamari's four), and a trail knows nothing in the first: counted cold, it lost a quarter of what it does in a game that has run for a while.
static double g_warm = 0.4;
struct Trail {
  std::vector<uint32_t> ring = std::vector<uint32_t>(rex::trail::kSize);
  rex::trail::Follower follower;
  struct Entry {
    uint64_t when;
    uint32_t e;
  };
  std::deque<Entry> coming;  // written, and not yet seen by the helper
  uint32_t w = rex::trail::kSize, seen = rex::trail::kSize, room = 0;  // w: entries written; seen: shown to the helper
  bool left = false;
  uint64_t clock = 0, fill[64]{}, busy = 0, fetched = 0;
  Helped lines;
  Trail() {
    follower.Start(ring.data());
    follower.ahead = g_trail_ahead;
    follower.lines = g_trail_lines;
    follower.near = g_trail_near;
  }
  // The helper's own time, up to `now`: an entry read and placed is about 14 cycles, a line asked for 6.
  void Work(uint64_t now, L2& l2) {
    for (;;) {
      while (!coming.empty() && coming.front().when <= clock) {
        ++seen;
        coming.pop_front();
      }
      if (clock >= now) return;
      const auto Want = [&](uint32_t l) {
        clock += 6, busy += 6;
        if (l2.Touch(l)) return;
        ++fetched;
        uint64_t* b = &fill[0];
        for (uint32_t j = 1; j < g_trail_fills; ++j)
          if (fill[j] < *b) b = &fill[j];
        if (*b > clock) busy += *b - clock, clock = *b;
        *b = clock + kMemoryCycles;
        lines.Set(l, *b);
      };
      const uint32_t took = follower.Step(seen & rex::trail::kMask, 1, 8, Want, &left);
      clock += 14 * took, busy += 14 * took;
      if (took && !(follower.counts.entries & 15)) fetched += !l2.Touch(room + (uint32_t(follower.counts.entries >> 4) & (rex::trail::kMask >> 4)));  // the old round
      if (took || left) continue;
      const uint64_t next = coming.empty() ? now : coming.front().when;
      clock = std::max(clock, std::min(next, now));
    }
  }
  void Visit(uint32_t e, uint64_t now, L2& l2) {
    if (!(w & 15)) fetched += !l2.Touch(room + (w >> 4 & (rex::trail::kMask >> 4)));  // a store: nobody waits for it
    ring[w++ & rex::trail::kMask] = e;
    coming.push_back({now + g_trail_delay, e});
  }
};

static void Run(const std::vector<Access>& trace, const Values& values, uint32_t sites, const Set& set, int ways, Result& out, std::vector<Site>* all_census, Mine* all_mine = nullptr) {
  std::vector<std::vector<const Rule*>> at(sites + 1);
  for (const auto& r : set.rules)
    if (r.first <= sites) at[r.first].push_back(&r.second);
  auto l2 = std::make_unique<L2>();
  l2->ways = ways;
  std::vector<Stride> stride(sites + 1);
  std::unique_ptr<GuestThread> threads[256];
  Stride none;
  Writers writers;
  struct Log {  // a kLog rule's, as the game has it (rex_pf_log_), and where it lies (its lines take the caches' room too)
    std::vector<uint32_t> at, found;
    uint32_t ea = 0, w = 0, r = 0, missed = 0xFFFFFFF0u;
    Stride writes, reads;
  };
  std::vector<Log> logs(set.rules.size());
  struct Word {  // a relative word just loaded
    uint32_t ea = 0, value = 0;
    uint8_t thread = 0;
    bool on = false;
  };
  std::vector<Word> words(g_relative.size());
  std::unique_ptr<Trail> trails[256];
  std::vector<rex::trail::Fan> fans;  // four rows each
  std::vector<uint32_t> fan_of(set.rules.size(), rex::trail::Fan::kMost);
  for (size_t k = 0; k < set.rules.size(); ++k)
    if (const Rule& r = set.rules[k].second; r.kind == Rule::kFan && !r.off.empty() && fans.size() < 4 * rex::trail::Fan::kMost) {
      std::vector<int> d;
      for (const auto& [off, far] : r.off) d.push_back(off);
      rex::trail::Fan rows[4];
      if (!rex::trail::FanRows(d.data(), uint32_t(d.size()), rows)) continue;
      fan_of[k] = uint32_t(fans.size() / 4);
      fans.insert(fans.end(), rows, rows + 4);
    }
  uint32_t room = 0x10000000u;
  for (size_t k = 0; k < set.rules.size(); ++k)
    if (const Rule& r = set.rules[k].second; r.kind == Rule::kLog || r.kind == Rule::kLogAt) {
      logs[k].at.resize(size_t(1) << r.bits);
      logs[k].found.resize(size_t(1) << (r.bits - 3));
      logs[k].ea = room;
      room += (64u + (4u << r.bits) + (4u << (r.bits - 3)) + 63u) & ~63u;
    }
  std::vector<Site>* census = nullptr;
  Mine* mine = nullptr;
  const CoreTable& core = set.core ? *set.core : g_core_table;
  const bool helper = !(set.name.size() >= 9 && set.name.compare(set.name.size() - 9, 9, "_nohelper") == 0);
  struct Before { uint64_t cycles = 0, fetched = 0, waited = 0, prefetch_waited = 0, prefetches = 0, trail = 0; };
  std::vector<Before> before(256);
  const size_t warm = size_t(double(trace.size()) * g_warm);
  for (size_t step = trace.size() - warm; step < 2 * trace.size(); ++step) {
    const size_t i = step < trace.size() ? step : step - trace.size();
    if (step == trace.size()) {
      census = all_census, mine = all_mine;
      for (int k = 0; k < 256; ++k) {
        if (threads[k]) {
          const Thread<Tag>& t = threads[k]->time;
          before[k] = {t.cycles, t.fetched, t.waited, t.prefetch_waited, t.prefetches, 0};
        }
        if (trails[k]) before[k].trail = trails[k]->fetched, trails[k]->follower.counts = {}, trails[k]->busy = 0;
      }
    }
    const Access& a = trace[i];
    const uint32_t site = a.what & 0xFFFFF, kind = (a.what >> 20 & 0xF) & ~uint32_t(site < g_loads.size() && g_loads[site]), th = a.what >> 24;
    if (!threads[th]) {
      threads[th] = std::make_unique<GuestThread>();
      if (g_core16[th]) threads[th]->time.core16 = g_core16[th];  // port 799
    }
    GuestThread& g = *threads[th];
    Thread<Tag>& t = g.time;
    if (kind & 2) {
      t.Prefetch(*l2, a.ea);
      t.Prefetch(*l2, a.ea + 64);
      continue;
    }
    ++out.accesses[th];
    if (site < core.c16.size()) t.next16 = core.c16[site], t.next_insts = core.insts[site];  // port 799
    t.Next([&](const Tag& l, uint64_t stood) {
      if (!census || g_uncounted[th]) return;
      (*census)[l.site].stall += stood;
      if (l.from.site) (*census)[l.from.site].behind += stood;
    });
    const auto Ask = [&](const Rule& r, uint32_t p, uint64_t when) {
      if (p < 0x10000u) return;
      for (const auto& [off, far] : r.off)
        if (!far || g_far_mode == 2) t.Prefetch(*l2, p + uint32_t(off), when);
        else if (g_far_mode == 1) ++t.prefetches, t.cycles += kPrefetchCost;
        else t.PrefetchFar(*l2, p + uint32_t(off), when);
    };
    const auto Read = [&](uint32_t ea, uint64_t from) {  // the look-ahead's own load, its swap, its test
      t.cycles += 5;     // seven instructions: the tests, the swap, the sum
      const auto x = t.Access(*l2, none, ea, from);
      if (t.IsLate(x.ready)) t.Wait(x.ready, {});
      return x.ready;
    };
    for (const Rule* r : at[site])
      if (r->kind == Rule::kAhead) Ask(*r, a.ea, 0);
    if (site < g_used_by.size())
      for (const uint32_t from : g_used_by[site]) {
        Word& w = words[from];
        if (!w.on || w.thread != th) continue;
        w.on = false;
        const Relative& q = g_relative[from];
        const uint32_t p = a.ea - uint32_t(q.disp), base = p - (w.value << q.shift);
        if (census && p >= 0x10000u) g.pointers.Add(p, t.now, from);
        for (const Rule* r : at[from])
          if (r->kind == Rule::kRel && ((w.ea ^ (w.ea + uint32_t(r->step))) >> 12) == 0) {
            const uint64_t when = Read(w.ea + uint32_t(r->step), 0);
            Ask(*r, base + (values.Get(w.ea + uint32_t(r->step), uint32_t(i)) << q.shift), when);
          }
      }
    for (const Rule* r : at[site])
      if ((r->kind == Rule::kArray || r->kind == Rule::kVia) && ((a.ea ^ (a.ea + uint32_t(r->step))) >> 12) == 0) {
        uint64_t when = Read(a.ea + uint32_t(r->step), 0);
        uint32_t p = values.Get(a.ea + uint32_t(r->step), uint32_t(i));
        bool there = true;
        for (const int f : r->fields) {
          if (!(there = Object(p))) break;
          when = Read(p + uint32_t(f), when);
          p = values.Get(p + uint32_t(f), uint32_t(i));
        }
        if (there) Ask(*r, p, when);
      }
    const auto Follow = [&](const Rule& rule, uint32_t p, uint64_t from) {
      Log& g = logs[size_t(rule.place)];
      const uint32_t m = uint32_t(g.at.size()) - 1, index = g.ea + 64 + 4 * (m + 1);
      t.cycles += 7;  // about eighteen instructions
      const auto state = t.Access(*l2, none, g.ea, 0);
      const auto was = t.Access(*l2, g.reads, g.ea + 64 + 4 * (g.r & m), state.ready);
      t.Access(*l2, g.writes, g.ea + 64 + 4 * (g.w & m), state.ready);
      if (t.IsLate(was.ready)) t.Wait(was.ready, {});
      const bool same = g.at[g.r & m] == p;
      if (same) ++g.r;
      if (!same || !(g.w & 7)) {
        t.cycles += 12;
        const uint32_t h = (p * 0x9E3779B1u) >> (35 - rule.bits);
        const auto f = t.Access(*l2, none, index + 4 * h, from);
        if (t.IsLate(f.ready)) t.Wait(f.ready, {});
        if (!same) {
          uint32_t d = 1;
          while (d < 8 && !(g.w - g.r > d && g.at[(g.r + d) & m] == p)) ++d;
          if (d < 8) {
            g.r += d + 1;
          } else {
            const uint32_t c = g.found[h];
            if (g.w - g.missed == 1 && g.w - c - 1 < m - 8 && g.at[c & m] == p) g.r = c + 1;
            g.missed = g.w;
          }
          if (g.w - g.r > m - 8) g.r = g.w - m / 2;
        }
        if (!(g.w & 7)) g.found[h] = g.w;
      }
      g.at[g.w++ & m] = p;
      Ask(rule, g.at[(g.r + uint32_t(rule.step) - 1) & m], was.ready);
    };
    const auto Write = [&](uint32_t e, uint32_t cost) {
      if (g_no_trail[th]) return;
      if (!trails[th]) {
        trails[th] = std::make_unique<Trail>();
        trails[th]->room = 0x3000000u + (th << 15);
        trails[th]->follower.fans = fans.data();
        trails[th]->follower.rows = uint32_t(fans.size());
        t.helped = &trails[th]->lines;
      }
      t.cycles += cost;
      trails[th]->Visit(e, t.cycles, *l2);
    };
    for (const Rule* r : at[site])
      if (r->kind == Rule::kLogAt) Follow(*r, a.ea, 0);
      else if (r->kind == Rule::kTrail) Write(a.ea >> 6, g_trail_cost);
    if (trails[th] && helper) trails[th]->Work(t.cycles, *l2);  // port 799: a set named *_nohelper writes the trail, and nobody follows it
    auto x = t.Access(*l2, stride[site], a.ea);
    const bool store = kind & 1;
    if (g_snoop) {
      Writers::At& w = writers.Of(a.ea >> 6);
      if (w.line == a.ea >> 6 && w.thread != th) {
        if (x.l1_miss && !x.l2_miss) x.ready += g_snoop;
        w.line = 0xFFFFFFFFu;     // now shared, or this thread's
      }
      if (store) {
        w = {a.ea >> 6, uint8_t(th)};
        for (int k = 0; k < 256 && (k < 16 || threads[k]); ++k)
          if (k != int(th) && threads[k]) threads[k]->time.Lose(a.ea >> 6);
      }
    }
    if (g_native_mlp > 1 && site < g_native_site.size() && g_native_site[site] && x.ready > t.cycles)  // port 799
      x.ready = t.cycles + (x.ready - t.cycles) / g_native_mlp;
    const bool late = !store && t.IsLate(x.ready);
    if (mine) {
      if (late) mine->Late(th, site, a.ea, uint32_t(i));
      mine->Access(th, site, a.ea, a.value);
    }
    if (census && !g_uncounted[th]) {
      Site& s = (*census)[site];
      ++s.n;
      s.l1 += x.l1_miss;
      s.l2 += x.l2_miss;
      s.trips += late && x.l2_miss;
      Pointers<uint32_t>::Source from;
      if (late || x.l2_miss) from = g.pointers.Find(a.ea, t.now);
      if (from.site && !store && (x.l2_miss || x.ready > t.cycles + 2 * kL2Cycles)) Count((*census)[from.site], from, site);
      if (late) t.Wait(x.ready, {site, from});
    } else if (late) {
      t.Wait(x.ready, {site, {}});
    }
    if (site < words.size() && g_relative[site].use) words[site] = {a.ea, a.value, uint8_t(th), true};
    if (!a.value) continue;
    if (late) t.Pointer(a.value);
    for (const Rule* r : at[site]) {
      if (r->kind == Rule::kFan && fan_of[size_t(r->place)] < rex::trail::Fan::kMost) Write(rex::trail::FanEntry(a.value, fan_of[size_t(r->place)]), g_trail_cost + 1);
      if (r->kind == Rule::kLines) Ask(*r, a.value, x.ready);
      if (r->kind == Rule::kLog) Follow(*r, a.value, x.ready);
      if (r->kind == Rule::kList && Object(a.value)) Ask(*r, values.Get(a.value + uint32_t(r->step), uint32_t(i)), Read(a.value + uint32_t(r->step), x.ready));
    }
    if (!census) continue;
    Site& s = (*census)[site];
    const int32_t d = int32_t(a.ea - s.last_ea);
    if (d == s.step && d) ++s.regular;
    if (d == s.usual) ++s.usual_votes;
    else if (!s.usual_votes) s.usual = d, s.usual_votes = 1;
    else --s.usual_votes;
    s.step = d;
    s.last_ea = a.ea;
    if (const uint32_t link = a.ea - s.last_value; link < 4096) {
      if (link == s.link) ++s.chained;
      s.link = link;
    }
    if (const uint32_t gap = t.now - s.last_when; gap < 20000) s.gap += gap, ++s.gaps;
    s.last_when = t.now;
    if (const int32_t vd = int32_t(a.value - s.last_value); vd) {
      if (vd == s.value_step) ++s.value_regular, ++s.value_old;
      else if (!s.value_old) s.value_step = vd, s.value_old = 1, s.value_regular = 1;
      else --s.value_old;
    }
    s.last_value = a.value;
    if (a.value < 0x10000u || a.value >= 0xFFFF0000u) continue;
    ++s.parent_tries;
    if (const auto up = g.pointers.Find(a.ea, t.now); up.site) {
      if (up.site == s.parent && up.off == s.parent_off) ++s.parent_votes, ++s.parent_hits;
      else if (!s.parent_votes) s.parent = up.site, s.parent_off = up.off, s.parent_votes = s.parent_hits = 1;
      else --s.parent_votes;
    }
    g.pointers.Add(a.value, t.now, site);
  }
  for (int k = 0; k < 256; ++k)
    if (const Trail* q = trails[k].get()) {
      out.fetched += q->fetched - before[k].trail;
      if (g_trail_show)
        std::fprintf(stderr, "  trail of thread %d: %zu visits, %.1f %% as the last time, %.1f %% found again, %.1f %% new; %llu lines asked for, %llu from the memory; %.2f M cycles on the helper's core against %.2f M\n",
                     k, size_t(q->follower.counts.entries), 100.0 * q->follower.counts.same / q->follower.counts.entries, 100.0 * q->follower.counts.found / q->follower.counts.entries,
                     100.0 * q->follower.counts.lost / q->follower.counts.entries, (unsigned long long)q->follower.counts.asked,
                     (unsigned long long)(q->fetched - before[k].trail), q->busy / 1e6, (threads[k]->time.cycles - before[k].cycles) / 1e6);
    }
  for (int k = 0; k < 256; ++k)
    if (threads[k]) {
      const Thread<Tag>& t = threads[k]->time;
      const Before& b = before[k];
      out.cycles[k] += t.cycles - b.cycles;
      out.fetched += t.fetched - b.fetched;
      out.waited[k] += t.waited - b.waited;
      out.prefetch_waited[k] += t.prefetch_waited - b.prefetch_waited;
      out.prefetches[k] += t.prefetches - b.prefetches;
    }
}

// The sets up to the file's end, or to a line "go" or "census|SITES|OUT" (its parts in `order`; the paths may have spaces).
static std::vector<Set> ReadSets(std::FILE* f, std::vector<std::string>* order) {
  std::vector<Set> sets;
  static char line[1 << 16];
  while (std::fgets(line, sizeof line, f)) {
    if (order && (!std::strncmp(line, "census|", 7) || !std::strncmp(line, "mine|", 5))) {
      line[std::strcspn(line, "\r\n")] = 0;
      for (char* p = std::strtok(line, "|"); p; p = std::strtok(nullptr, "|")) order->push_back(p);
      break;
    }
    if (char* c = std::strchr(line, '#')) *c = 0;
    std::vector<char*> w;
    for (char* p = std::strtok(line, " \t\r\n"); p; p = std::strtok(nullptr, " \t\r\n")) w.push_back(p);
    if (w.empty()) continue;
    if (order && !std::strcmp(w[0], "go")) {
      order->push_back(w[0]);
      break;
    }
    if (!std::strcmp(w[0], "set")) {
      sets.push_back({w.size() > 1 ? w[1] : "", {}, nullptr});
      continue;
    }
    if (!std::strcmp(w[0], "core")) {  // this set's own core table (one load per file)
      static std::map<std::string, std::shared_ptr<const CoreTable>> loaded;
      if (sets.empty() || w.size() < 2) continue;
      auto& t = loaded[w[1]];
      if (!t) {
        auto n = std::make_shared<CoreTable>();
        if (!LoadCore(w[1], *n)) {
          std::fprintf(stderr, "no %s\n", w[1]);
          std::exit(1);
        }
        t = n;
      }
      sets.back().core = t;
      continue;
    }
    if (sets.empty()) sets.push_back({"rules", {}, nullptr});
    const std::string k = w.size() > 1 ? w[1] : "";
    Rule r{k == "lines" ? Rule::kLines : k == "ahead" ? Rule::kAhead : k == "list" ? Rule::kList : k == "array" ? Rule::kArray : k == "log" ? Rule::kLog : k == "logat" ? Rule::kLogAt : k == "rel" ? Rule::kRel : k == "trail" ? Rule::kTrail : k == "fan" ? Rule::kFan : Rule::kVia};
    size_t x = 2;
    if (r.kind >= Rule::kList) r.step = std::atoi(w.at(x++));
    if (r.kind == Rule::kLog || r.kind == Rule::kLogAt) {
      r.step = std::clamp(r.step, 1, 16);
      r.bits = std::clamp(std::atoi(w.at(x++)), 6, 16);
    }
    if (r.kind == Rule::kVia)
      for (int n = k == "path3" ? 3 : k == "path2" ? 2 : 1; n--;) r.fields.push_back(std::atoi(w.at(x++)));
    for (; x < w.size(); ++x) r.off.push_back({std::atoi(w[x]), w[x][std::strlen(w[x]) - 1] == 'f'});
    r.place = int(sets.back().rules.size());
    sets.back().rules.push_back({uint32_t(std::atoi(w[0])), r});
  }
  return sets;
}

int main(int argc, char** argv) {
  std::vector<const char*> traces;
  const char *sets_path = nullptr, *names = nullptr, *census_path = nullptr;
  bool serve = false;
  int ways = 6, jobs = int(std::max(1u, std::thread::hardware_concurrency()));
  for (int k = 1; k < argc; ++k) {
    const std::string a = argv[k];
    if (a == "--sets") sets_path = argv[++k];
    else if (a == "--serve") serve = true;
    else if (a == "--far-mode") g_far_mode = std::clamp(std::atoi(argv[++k]), 0, 2);
    else if (a == "--no-trail") {
      for (const char* p = argv[++k]; *p; p += std::strcspn(p, ","), p += *p == ',') g_no_trail[std::atoi(p) & 255] = true;
    }
    else if (a == "--census-threads") {  // port 1556: only these threads' accesses are counted; the others still run and share the L2
      std::fill(std::begin(g_uncounted), std::end(g_uncounted), true);
      for (const char* p = argv[++k]; *p; p += std::strcspn(p, ","), p += *p == ',') g_uncounted[std::atoi(p) & 255] = false;
    }
    else if (a == "--drop") {
      for (const char* p = argv[++k]; *p; p += std::strcspn(p, ","), p += *p == ',') g_drop[std::atoi(p) & 255] = true;
    }
    else if (a == "--loads") {
      for (const char* p = argv[++k]; *p; p += std::strcspn(p, ","), p += *p == ',') {
        const uint32_t site = uint32_t(std::atoi(p));
        if (g_loads.size() <= site) g_loads.resize(site + 1);
        g_loads[site] = 1;
      }
    }
    else if (a == "--rel") {
      std::FILE* f = std::fopen(argv[++k], "r");
      if (!f) return std::fprintf(stderr, "no %s\n", argv[k]), 1;
      unsigned from, use;
      for (Relative r; std::fscanf(f, "%u %u %d %d", &from, &use, &r.disp, &r.shift) == 4;) {
        if (!from || !use || from >= 1u << 20 || use >= 1u << 20 || r.shift < 0 || r.shift > 31) return std::fprintf(stderr, "%s: not a relative word: %u %u %d %d\n", argv[k], from, use, r.disp, r.shift), 1;
        if (from < g_relative.size() && g_relative[from].use) continue;  // once a word
        r.use = use;
        if (g_relative.size() <= from) g_relative.resize(from + 1);
        if (g_used_by.size() <= use) g_used_by.resize(use + 1);
        g_relative[from] = r;
        g_used_by[use].push_back(from);
      }
      std::fclose(f);
    }
    else if (a == "--ways") ways = std::atoi(argv[++k]);
    else if (a == "--memory") kMemoryCycles = uint64_t(std::atoi(argv[++k]));
    else if (a == "--l2") kL2Cycles = uint64_t(std::atoi(argv[++k]));
    else if (a == "--fills") kFills = std::min(kMostFills, uint32_t(std::atoi(argv[++k])));
    else if (a == "--far") kFarFills = std::min(kMostFills, uint32_t(std::atoi(argv[++k])));
    else if (a == "--snoop") g_snoop = uint64_t(std::atoi(argv[++k]));
    else if (a == "--trail-ahead") g_trail_ahead = uint32_t(std::atoi(argv[++k]));
    else if (a == "--trail-lines") g_trail_lines = uint32_t(std::atoi(argv[++k]));
    else if (a == "--trail-near") g_trail_near = uint32_t(std::atoi(argv[++k]));
    else if (a == "--trail-delay") g_trail_delay = uint32_t(std::atoi(argv[++k]));
    else if (a == "--trail-fills") g_trail_fills = uint32_t(std::clamp(std::atoi(argv[++k]), 1, 64));
    else if (a == "--trail-cost") g_trail_cost = uint32_t(std::atoi(argv[++k]));
    else if (a == "--trail-show") g_trail_show = true;
    else if (a == "--warm") g_warm = std::clamp(std::atof(argv[++k]), 0.0, 1.0);
    else if (a == "--window") kWindow = uint32_t(std::atoi(argv[++k]));
    // port 799 (2026-12-15): what the console asked for besides the caches (app/src/cpu/miss_model.h has what each is)
    else if (a == "--core-all") kCore16 = uint32_t(std::clamp(std::atoi(argv[++k]), 1, 4096));
    else if (a == "--core") {
      const char* q = argv[++k];
      const int th = std::atoi(q);
      const char* c = std::strchr(q, ':');
      if (!c || th < 0 || th > 255) return std::fprintf(stderr, "--core THREAD:SIXTEENTHS\n"), 1;
      g_core16[th] = uint32_t(std::clamp(std::atoi(c + 1), 1, 4096));
    }
    else if (a == "--pf-cost") kPrefetchCost = uint32_t(std::atoi(argv[++k]));
    else if (a == "--window-insts") kWindowInsts = uint32_t(std::atoi(argv[++k]));
    else if (a == "--native-mlp") g_native_mlp = uint32_t(std::clamp(std::atoi(argv[++k]), 1, 64));
    else if (a == "--native-sites") {
      std::FILE* f = std::fopen(argv[++k], "r");
      if (!f) return std::fprintf(stderr, "no %s\n", argv[k]), 1;
      unsigned s;
      while (std::fscanf(f, "%u", &s) == 1) {
        if (s >= g_native_site.size()) g_native_site.resize(s + 1);
        g_native_site[s] = true;
      }
      std::fclose(f);
    }
    else if (a == "--default-insts") kDefaultInsts = uint32_t(std::atoi(argv[++k]));
    else if (a == "--core-table") {  // lines "SITE SIXTEENTHS INSTRUCTIONS"
      ++k;
      if (!LoadCore(argv[k], g_core_table)) return std::fprintf(stderr, "no %s\n", argv[k]), 1;
    }
    else if (a == "--page-bits") kPageBits = uint32_t(std::clamp(std::atoi(argv[++k]), 0, 30));
    else if (a == "--tlb2") kTlb2Cycles = uint32_t(std::atoi(argv[++k]));
    else if (a == "--tlb-from") kTlbFrom = uint32_t(std::strtoul(argv[++k], nullptr, 16));
    else if (a == "--walk") kWalkCycles = uint32_t(std::atoi(argv[++k]));
    else if (a == "--pf-tlb") kPrefetchTlb = uint32_t(std::clamp(std::atoi(argv[++k]), 0, 2));
    else if (a == "--queue") kQueueCycles = uint32_t(std::atoi(argv[++k]));
    else if (a == "--far-extra") kFarExtra = uint32_t(std::atoi(argv[++k]));
    else if (a == "--stride-conf") kStrideConf = uint32_t(std::clamp(std::atoi(argv[++k]), 1, 16));
    else if (a == "--stride-range") kStrideRange = uint32_t(std::clamp(std::atoi(argv[++k]), 1, 4096));
    else if (a == "--jobs") jobs = std::atoi(argv[++k]);
    else if (a == "--census") names = argv[++k], census_path = argv[++k];
    else traces.push_back(argv[k]);
  }
  if (traces.empty() || (!sets_path && !serve)) return std::puts("miss_replay TRACE.bin ... --sets SETS [--ways N] [--jobs N] [--census SITES OUT]"), 1;
  std::vector<std::vector<Access>> in(traces.size());
  std::vector<Values> values(traces.size());
  uint32_t sites = 0;
  // 2026-12-16: the traces read and their value tables built at once, one thread a trace (the sort was most of the start).
  std::vector<uint32_t> most(traces.size(), 0);
  std::vector<char> missing(traces.size(), 0);
  {
    std::vector<std::thread> loaders;
    for (size_t k = 0; k < traces.size(); ++k)
      loaders.emplace_back([&, k] {
        std::FILE* f = std::fopen(traces[k], "rb");
        if (!f) { missing[k] = 1; return; }
        std::fseek(f, 0, SEEK_END);
#if defined(_WIN32)
        const long long size = _ftelli64(f);
#else
        const long long size = ftell(f);
#endif
        std::rewind(f);
        in[k].resize(size_t(size) / sizeof(Access));
        in[k].resize(std::fread(in[k].data(), sizeof(Access), in[k].size(), f));
        std::fclose(f);
        for (const Access& a : in[k]) most[k] = std::max(most[k], a.what & 0xFFFFFu);
        std::erase_if(in[k], [](const Access& a) { return g_drop[a.what >> 24]; });
        values[k].Build(in[k]);
      });
    for (std::thread& t : loaders) t.join();
  }
  for (size_t k = 0; k < traces.size(); ++k) {
    if (missing[k]) return std::fprintf(stderr, "no %s\n", traces[k]), 1;
    sites = std::max(sites, most[k]);
  }
  std::vector<Set> sets;
  const auto Census = [&](const char* names, const char* census_path) {
    std::vector<Site> c(sites + 1);
    Result r;
    for (size_t k = 0; k < in.size(); ++k) Run(in[k], values[k], sites, sets.at(0), ways, r, &c);
    std::vector<std::string> where(sites + 1);
    if (std::FILE* f = std::fopen(names, "r")) {
      char line[1024];
      while (std::fgets(line, sizeof line, f)) {
        line[std::strcspn(line, "\r\n")] = 0;
        const uint32_t id = uint32_t(std::atoi(line));
        if (const char* q = std::strchr(line, ' '); q && id <= sites) where[id] = q + 1;
      }
      std::fclose(f);
    }
    std::FILE* f = std::fopen(census_path, "w");
    if (!f) return 1;
    for (int k = 0; k < 256; ++k)
      if (r.accesses[k]) std::fprintf(f, "# thread: %llu accesses, %llu cycles, %llu waiting for loads, %llu in %llu prefetches\n", (unsigned long long)r.accesses[k],
                                      (unsigned long long)r.cycles[k], (unsigned long long)r.waited[k], (unsigned long long)r.prefetch_waited[k], (unsigned long long)r.prefetches[k]);
    for (uint32_t i = 1; i <= sites; ++i) {
      const Site& s = c[i];
      if (!s.n || where[i].empty()) continue;
      std::fprintf(f, "%u %s %llu %llu %llu 0", i, where[i].c_str(), (unsigned long long)s.n, (unsigned long long)s.l1, (unsigned long long)(s.stall / kMemoryCycles));
      if (s.behind) {
        std::fprintf(f, " | %d %llu %llu %u %llu %d %llu %llu :", s.usual, (unsigned long long)s.regular, (unsigned long long)(s.behind / kMemoryCycles), s.link,
                     (unsigned long long)s.chained, s.value_step, (unsigned long long)s.value_regular, (unsigned long long)(s.gap / (s.gaps ? s.gaps : 1)));
        for (const Line& l : s.lines)
          if (l.misses) std::fprintf(f, " %d %llu %llu %u", int(l.off), (unsigned long long)l.misses, (unsigned long long)(l.lead / l.misses), l.by);
        std::fputs(" |", f);
        if (s.parent) std::fprintf(f, " ^ %u %u %u %u", s.parent, s.parent_off, s.parent_hits, s.parent_tries ? s.parent_tries : 1);
      }
      std::fputc('\n', f);
    }
    // Port 1557: a wait is booked on the load that stands first, and one or two in its shadow show next to none. Their own trips to the memory, for the search.
    for (uint32_t i = 1; i <= sites; ++i)
      if (c[i].trips && !where[i].empty()) std::fprintf(f, "# trips: %u %llu\n", i, (unsigned long long)c[i].trips);
    std::fclose(f);
    return 0;
  };
  const auto Dig = [&](const char* asked, const char* path, int hops) {
    Mine m;
    m.hops = uint32_t(std::clamp(hops, 0, 3));
    if (std::FILE* f = std::fopen(asked, "r")) {
      for (unsigned s; std::fscanf(f, "%u", &s) == 1;) m.waits[s];
      std::fclose(f);
    }
    Result r;
    for (size_t k = 0; k < in.size(); ++k) {
      m.Start(values[k]);
      Run(in[k], values[k], sites, sets.at(0), ways, r, nullptr, &m);
    }
    std::FILE* f = std::fopen(path, "w");
    if (!f) return 1;
    for (const auto& [site, w] : m.waits)
      for (const auto& [key, s] : w.by)
        if (w.all >= 24 && s.count * 5 >= w.all)
          std::fprintf(f, "%u %u %c %d %u %llu\n", site, uint32_t(key >> 32), key >> 31 & 1 ? 'v' : 'a', int(uint32_t(key) & 0x7FFFFFFF) - 65536,
                       s.count * 1000 / w.all, (unsigned long long)(s.lead / s.count));
    for (const auto& [site, w] : m.waits)
      for (const auto& [c, s] : w.chains) {
        if (w.all_followed < 24 || s.count * 8 < w.all_followed) continue;      // (each object of a short array has its part of the waits only)
        static constexpr const char* kKind[] = {"array", "via", "path2", "path3"};
        std::fprintf(f, "%u %u %s", site, c[0], kKind[c[2] - 1 + c[1]]);
        if (c[1]) std::fprintf(f, ":0");
        std::fprintf(f, ":%d", int32_t(c[3]));
        if (c[2] > 1) std::fprintf(f, ":%u", c[4]);
        if (c[2] > 2) std::fprintf(f, ":%u", c[5]);
        std::fprintf(f, " %u %u %llu\n", c[6], s.count * 1000 / w.all_followed, (unsigned long long)(s.lead / s.count));
      }
    std::fclose(f);
    return 0;
  };
  const auto Score = [&] {
    // 2026-12-16: one work item a (set, trace) pair, the longest traces first, so every core stays busy to the end; each item its
    // own result, added up in a fixed order (the same sums as one set's traces run one after another).
    const size_t T = in.size(), items = sets.size() * T;
    std::vector<Result> part(items), out(sets.size());
    std::vector<size_t> order(items);
    for (size_t x = 0; x < items; ++x) order[x] = x;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return in[a % T].size() > in[b % T].size(); });
    std::atomic<size_t> next{0};
    std::vector<std::thread> pool;
    for (int j = 0; j < std::min<int>(jobs, int(items)); ++j)
      pool.emplace_back([&] {
        for (size_t q; (q = next++) < items;) {
          const size_t x = order[q], i = x / T, k = x % T;
          Run(in[k], values[k], sites, sets[i], ways, part[x], nullptr);
        }
      });
    for (std::thread& t : pool) t.join();
    for (size_t x = 0; x < items; ++x) {
      Result& o = out[x / T];
      const Result& r = part[x];
      o.fetched += r.fetched;
      for (int k = 0; k < 256; ++k)
        o.accesses[k] += r.accesses[k], o.cycles[k] += r.cycles[k], o.waited[k] += r.waited[k],
            o.prefetch_waited[k] += r.prefetch_waited[k], o.prefetches[k] += r.prefetches[k];
    }
    for (size_t i = 0; i < sets.size(); ++i) {
      uint64_t all = 0;
      for (uint64_t c : out[i].cycles) all += c;
      std::printf("%s %llu fetched:%llu", sets[i].name.c_str(), (unsigned long long)all, (unsigned long long)out[i].fetched);
      for (int k = 0; k < 256; ++k)
        if (out[i].cycles[k] * 100 > all)
          std::printf(" %d:%llu:%llu:%llu:%llu", k, (unsigned long long)out[i].cycles[k], (unsigned long long)out[i].waited[k], (unsigned long long)out[i].prefetch_waited[k],
                      (unsigned long long)out[i].prefetches[k]);
      std::putchar('\n');
    }
  };
  if (!serve) {
    std::FILE* f = std::fopen(sets_path, "r");
    if (!f) return std::fprintf(stderr, "no %s\n", sets_path), 1;
    sets = ReadSets(f, nullptr);
    std::fclose(f);
    if (census_path) return Census(names, census_path);
    Score();
    return 0;
  }
#if defined(_WIN32)
  _setmode(_fileno(stdin), _O_BINARY);  // port 2013 (splatterhouse-nx, 2026-12-24): read as text from a pipe, a "set" line was lost now and then
#endif
  for (;;) {
    std::vector<std::string> order;
    sets = ReadSets(stdin, &order);
    if (order.empty()) return 0;  // the input ended
    if (order[0] == "go") Score();
    else if (order[0] == "mine" && (order.size() == 3 || order.size() == 4) && !sets.empty()) {
      if (Dig(order[1].c_str(), order[2].c_str(), order.size() == 4 ? std::atoi(order[3].c_str()) : 0)) std::puts("failed");
    }
    else if (order.size() != 3 || sets.empty() || Census(order[1].c_str(), order[2].c_str())) std::puts("failed");
    std::puts("done");
    std::fflush(stdout);
  }
}
