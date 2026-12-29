/*
 * The probe renut_mem_where (port 1540): why a trip to the memory costs what it does while a game runs, and where in the DRAM our
 * things lie. A measurement, no speed-up. Off (0, the default): no thread, no memory, one load and a branch a timed frame.
 *
 * On: a thread of its own on core 3 (when the process may use it) reads some 5,000 lines of its own choice over 24 ms every so often, of memory that
 * lies idle in the heap: it only reads, and the lines it drops from the caches first (dc civac) are written back, so nothing anybody
 * owns can change. Per piece of 32 dependent loads it notes the time, the DRAM rank, and how much of it main and the draw thread ran;
 * the GPU's timestamps (gpu_profile.cpp) then say which pass was on. Pieces in which this thread did not have its core are left out.
 *
 * Physical addresses come from svcQueryPhysicalAddress: of this process's own memory only, on a console only (an emulator does not
 * have the call and may end the program at it). mem_where_rule.h has the arithmetic, tools/tests/mem_where_test.cpp tests it.
 */
#if defined(__SWITCH__)

#include "mem_where_rule.h"
#include "rex/mem_where.h"

#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <switch.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <utility>

extern "C" char *fake_heap_start, *fake_heap_end;                               /* libnx: the malloc heap; the GPU's region lies above its end */
extern "C" size_t RexGmBacking(size_t index, uint64_t* address, size_t* length); /* guest_memory_switch.cpp */

namespace {

using namespace rex::where;

constexpr size_t kPiece = 32, kPieceMax = 512, kFrames = 16;
constexpr uint64_t kRankSize4 = 0x80000000ull, kRankSize8 = 0x100000000ull;

RexMemWhereSetup g_setup;
Thread g_thread;
int g_core = -2;
std::atomic<bool> g_on{false};
Frame* g_frames = nullptr; /* kFrames of them: the render thread fills, the probe's thread empties */
std::atomic<uint32_t> g_frame_in{0}, g_frame_out{0};
char g_names[kLabels][kNameBytes];
std::atomic<uint8_t> g_named[kLabels];

[[gnu::format(printf, 1, 2)]] void Say(const char* form, ...) {
    char line[320];
    int at = snprintf(line, sizeof(line), "[where] ");
    va_list args;
    va_start(args, form);
    vsnprintf(line + at, sizeof(line) - size_t(at), form, args);
    va_end(args);
    g_setup.emit(line);
}

inline void Drop(const void* p) { __asm__ volatile("dc civac, %0" : : "r"(p) : "memory"); }
inline void Clean(const void* p) { __asm__ volatile("dc cvac, %0" : : "r"(p) : "memory"); }
inline void Sync() { __asm__ volatile("dsb sy\n isb" ::: "memory"); }
inline u64 Now() { Sync(); return armGetSystemTick(); }
inline double Ns(u64 ticks) { return double(ticks) * (625.0 / 12.0); }
inline u64 Touch(u64 at) { u64 v; __asm__ volatile("ldr %0, [%1]" : "=r"(v) : "r"(at) : "memory"); return v; }

/* n loads, each waiting for the one before. The addresses come from a table: what the lines hold is never used. */
[[gnu::noinline]] u64 Walk(u64 base, const uint32_t* at, size_t n) {
    u64 dep = 0;
    for (size_t i = 0; i < n; i++) __asm__ volatile("ldr %0, [%1, %0]\n and %0, %0, xzr" : "+r"(dep) : "r"(base + at[i]) : "memory");
    return dep;
}
/* Groups of k loads that wait for the whole group before; the lines asked for first by 'pldl2keep' or not. */
[[gnu::noinline]] u64 Groups(u64 base, const uint32_t* at, size_t n, size_t k, bool ask) {
    u64 dep = 0;
    for (size_t i = 0; i + k <= n; i += k) {
        if (ask) for (size_t j = 0; j < k; j++) __asm__ volatile("prfm pldl2keep, [%0, %1]" : : "r"(base + at[i + j]), "r"(dep));
        u64 all = 0;
        for (size_t j = 0; j < k; j++) {
            u64 v;
            __asm__ volatile("ldr %0, [%1, %2]" : "=r"(v) : "r"(base + at[i + j]), "r"(dep) : "memory");
            all |= v;
        }
        __asm__ volatile("and %0, %1, xzr" : "=r"(dep) : "r"(all));
    }
    return dep;
}
[[gnu::noinline]] u64 Pairs(u64 base, const uint32_t (*p)[2], size_t n, bool together) {
    u64 dep = 0;
    for (size_t i = 0; i < n; i++) {
        u64 a, b;
        __asm__ volatile("ldr %0, [%1, %2]" : "=r"(a) : "r"(base + p[i][0]), "r"(dep) : "memory");
        if (!together) __asm__ volatile("and %0, %1, xzr" : "=r"(dep) : "r"(a));
        __asm__ volatile("ldr %0, [%1, %2]" : "=r"(b) : "r"(base + p[i][1]), "r"(dep) : "memory");
        __asm__ volatile("and %0, %1, xzr" : "=r"(dep) : "r"(a | b));
    }
    return dep;
}
/* n loads by ONE instruction at a steady step, each waiting for the one before: does the hardware run ahead of them? */
[[gnu::noinline]] u64 Steps(u64 at, ptrdiff_t step, size_t n) {
    u64 dep = 0;
    __asm__ volatile(
        "1: ldr %0, [%1, %0]\n and %0, %0, xzr\n add %1, %1, %3\n subs %2, %2, #1\n b.ne 1b"
        : "+r"(dep), "+r"(at), "+r"(n) : "r"(step) : "memory", "cc");
    return dep;
}

void Warm(const uint32_t* at, size_t n) { for (size_t i = 0; i < n; i += 16) Touch(reinterpret_cast<u64>(at + i)); Touch(reinterpret_cast<u64>(at + n - 1)); }
void DropAll(u64 base, const uint32_t* at, size_t n) {
    Touch(base), Touch(base + 0x100000);  /* the TLB: a 2 MB block is two entries of the A57's first level */
    for (size_t i = 0; i < n; i++) Drop(reinterpret_cast<const void*>(base + at[i]));
    Sync();
}

/* ---- where things lie ---- */

std::mutex g_places;              /* one question round at a time: RexMemWhereMap may come from another thread */
bool g_asked = false;
bool g_physical = false;          /* may the call be made, and did it answer */
bool g_page_answers = false;      /* it gives the page's own address, not the start of the piece */
u32 g_refused = 0;
uint64_t g_rank_size = kRankSize4;

void Ask(std::vector<Run>& runs, u64 lo, u64 hi) {
    for (u64 va = lo; va < hi;) {
        MemoryInfo info{};
        u32 page = 0;
        if (R_FAILED(svcQueryMemory(&info, &page, va)) || info.addr + info.size <= va) return;
        const u64 end = std::min<u64>(hi, info.addr + info.size);
        while (va < end && (info.perm & Perm_R) && !(info.perm & Perm_X)) {
            PhysicalMemoryInfo p{};
            const Result rc = svcQueryPhysicalAddress(&p, va);
            if (R_FAILED(rc)) { g_refused = rc; break; }
            const u64 piece_end = p.virtual_address + p.size;
            if (p.virtual_address > va || piece_end <= va) { g_refused = 1; break; }
            const u64 n = std::min(end, piece_end) - va;
            AddRun(runs, va, g_page_answers ? p.physical_address : p.physical_address + (va - p.virtual_address), n);
            va += n;
        }
        va = std::max(va, end);
    }
}
void StartPhysical() {
    if (std::exchange(g_asked, true)) return;
    if (envGetOwnProcessHandle() == INVALID_HANDLE || !envIsSyscallHinted(0x54)) return;
    const u64 at = (reinterpret_cast<u64>(fake_heap_start) + kBlock - 1) & ~u64(kBlock - 1);
    PhysicalMemoryInfo a{}, b{};
    const Result rc = svcQueryPhysicalAddress(&a, at);
    if (R_FAILED(rc) || R_FAILED(svcQueryPhysicalAddress(&b, at + 0x1000))) { g_refused = rc; return; }
    g_physical = a.physical_address >= kDramBase;
    g_page_answers = a.virtual_address == b.virtual_address && a.physical_address != b.physical_address;
}
u64 HeapEnd() {
    u64 at = reinterpret_cast<u64>(fake_heap_end);
    for (int i = 0; i < 4096; i++) {
        MemoryInfo info{};
        u32 page = 0;
        if (R_FAILED(svcQueryMemory(&info, &page, at)) || (info.type & 0xFF) != MemType_Heap || !info.size) break;
        at = info.addr + info.size;
    }
    return at;
}
void SayShare(const char* what, const std::vector<Run>& runs, u64 lo, u64 hi) {
    uint64_t in[2];
    RankBytes(runs, lo, hi, g_rank_size, in);
    Say("%s: %llu MB in the DRAM's rank 0, %llu MB in rank 1 (%zu pieces)", what, (unsigned long long)in[0] >> 20, (unsigned long long)in[1] >> 20, runs.size());
}
/* The GPU's blocks of 2 MB and more, by size: the big ones are the render targets, and a size tells which. */
void SayBlocks() {
    std::map<uint64_t, std::array<uint64_t, 3>, std::greater<>> by_size;
    g_setup.blocks(&by_size, [](void* to, uint64_t address, uint64_t size) {
        if (size < kBlock) return;
        std::vector<Run> runs;
        Ask(runs, address, address + size);
        uint64_t in[2];
        RankBytes(runs, address, address + size, g_rank_size, in);
        auto& x = (*static_cast<decltype(by_size)*>(to))[size];
        x[0]++, x[1] += in[0], x[2] += in[1];
    });
    int lines = 0;
    for (const auto& [size, x] : by_size)
        if (lines++ < 20) Say("GPU blocks of %llu KB: %llu; %llu MB in rank 0, %llu MB in rank 1", (unsigned long long)size >> 10, (unsigned long long)x[0], (unsigned long long)x[1] >> 20, (unsigned long long)x[2] >> 20);
}
void SayPlaces(bool pieces) {
    std::lock_guard<std::mutex> lock(g_places);
    StartPhysical();
    if (!g_physical) {
        Say("physical addresses: not to be had (0x%X)%s", g_refused, envGetOwnProcessHandle() == INVALID_HANDLE ? ": an emulator" : "");
        return;
    }
    const u64 start = reinterpret_cast<u64>(fake_heap_start), top = reinterpret_cast<u64>(sbrk(0)), low = reinterpret_cast<u64>(fake_heap_end), end = HeapEnd();
    std::vector<Run> cpu, idle, gpu, guest;
    Ask(cpu, start, top), Ask(idle, top, low), Ask(gpu, low, end);
    for (size_t i = 0;; i++) {
        uint64_t at = 0;
        size_t length = 0;
        if (!RexGmBacking(i, &at, &length)) break;
        Ask(guest, at, at + length);
    }
    for (const auto* r : {&cpu, &idle, &gpu, &guest})
        for (const Run& x : *r) if (x.pa + x.size > kDramBase + 2 * kRankSize4) g_rank_size = kRankSize8;
    if (pieces) {
        std::vector<Run> all;
        for (const auto* r : {&cpu, &idle, &gpu}) for (const Run& x : *r) AddRun(all, x.va, x.pa, x.size);
        for (size_t i = 0; i < all.size() && i < 40; i++)
            Say("heap + %llu MB: %llu KB at physical 0x%llX (rank %u)%s", (unsigned long long)(all[i].va - start) >> 20, (unsigned long long)all[i].size >> 10,
                (unsigned long long)all[i].pa, unsigned(PlaceOf(all[i].pa, g_rank_size).rank), (all[i].va ^ all[i].pa) & (kBlock - 1) ? ", not in line with 2 MB blocks" : "");
        if (all.size() > 40) Say("... %zu pieces in all", all.size());
    }
    SayShare("the game's memory", guest, 0, ~u64(0));
    SayShare("the GPU's region", gpu, low, end);
    SayShare("the program's heap (the game's part of it does not answer)", cpu, start, top);
    if (g_setup.blocks) SayBlocks();
    if (g_refused) Say("a question was refused: 0x%X", g_refused);
}

/* ---- the slices ---- */

/* What two pieces of eight do instead of 32 loads in a chain. */
enum Extra { kL2Hit, kLoads2, kLoads4, kLoads6, kLoads8, kAsk6, kAsk12, kAsk24, kUncachedRead, kUncachedWrite, kUncachedPublish, kCachedPublish, kExtras };
const char* const kExtraName[kExtras] = {"an L2 hit", "2 loads at once", "4 loads", "6 loads", "8 loads", "6 by pldl2keep", "12 by pldl2keep", "24 by pldl2keep",
                                         "an uncached load", "64 B written uncached, dsb", "64 B written uncached, dmb ishst, a store", "64 B written, dc cvac, dsb"};
constexpr uint8_t kGroup[kAsk24 + 1] = {0, 2, 4, 6, 8, 6, 12, 24};

struct Half {
    Spread trip[2];
    Spread extra[kExtras];
};
struct Work {
    uint32_t at[kPieceMax];
    u64 block[2] = {};
    Half half[2];
    PassTable table;
    Rng rng;
    u8* own = nullptr;      /* 2 MB, cached */
    u8* uncached = nullptr; /* 128 KB, uncached only while it is asked (Uncached) */
    u64 slices = 0, pieces = 0, cut = 0, unknown = 0, no_block[2] = {};
    unsigned extra = 0;
    GpuClock clock;
    u64 raw0 = 0;
    double cpu0 = 0;
    Handle self = 0, thread[2] = {};
    Runs runs[2];
    std::vector<Sample> samples;
};

u64 ThreadTicks(Handle h) {
    u64 t = 0;
    return h && R_SUCCEEDED(svcGetInfo(&t, InfoType_ThreadTickCount, h, UINT64_MAX)) ? t : 0;
}

/* The GPU's counter and the moment it was read: the quickest of 16 questions. */
bool ReadGpu(u64& raw, double& cpu) {
    u64 best = ~u64(0);
    for (int i = 0; i < 16; i++) {
        u64 v = 0;
        const u64 a = armGetSystemTick();
        if (R_FAILED(nvGpuGetTimestamp(&v))) return false;
        const u64 b = armGetSystemTick();
        if (b - a < best) best = b - a, raw = v, cpu = Ns(a) + Ns(b - a) / 2;
    }
    return true;
}

/*
 * The idle memory between malloc's and the GPU's region, 16 MB off both. It is asked again before every piece: what malloc hands out
 * may become the game's memory, whose backing nobody can read any more.
 */
constexpr u64 kApart = 16u << 20;
bool Idle(u64 block) {
    return block && block >= reinterpret_cast<u64>(sbrk(0)) + kApart && block + kBlock + kApart <= reinterpret_cast<u64>(fake_heap_end);
}
void PickBlocks(Work& w) {
    if (!g_physical) {
        w.block[0] = reinterpret_cast<u64>(w.own);  /* no addresses: one block, called rank 0 */
        return;
    }
    if (w.slices % 16 == 0 || (!Idle(w.block[0]) && !Idle(w.block[1]))) {
        const u64 lo = reinterpret_cast<u64>(sbrk(0)) + kApart, hi = reinterpret_cast<u64>(fake_heap_end) - kApart;
        std::vector<Run> runs;
        if (hi > lo) Ask(runs, lo, hi);
        for (unsigned r = 0; r < 2; r++) w.block[r] = PickBlock(runs, lo, hi, r, g_rank_size);
    }
    for (unsigned r = 0; r < 2; r++) w.no_block[r] += !w.block[r];
}
bool Usable(const Work& w, u64 block) { return block == reinterpret_cast<u64>(w.own) || Idle(block); }

/*
 * Uncached for as long as this lives, never longer: a program started again in this process would find it in its heap, and an atomic
 * operation on uncached memory never ends on the hardware.
 */
constexpr size_t kUncached = 0x20000;
struct Uncached {
    u8* const at;
    bool on;
    explicit Uncached(u8* p) : at(p) {
        armDCacheFlush(at, kUncached);
        on = R_SUCCEEDED(svcSetMemoryAttribute(at, kUncached, 8, 8));
    }
    ~Uncached() { if (on) svcSetMemoryAttribute(at, kUncached, 8, 0); }
    Uncached(const Uncached&) = delete;
    Uncached& operator=(const Uncached&) = delete;
};

/* One of the other questions, its ns a group (a line, for those without groups); -1: it cannot be asked. */
double AskExtra(Work& w, unsigned which, u64 base) {
    constexpr size_t kLines = 48, kFew = 16;
    PickLines(w.at, kLines, w.rng);
    Warm(w.at, kLines);
    if (which <= kAsk24) {
        DropAll(base, w.at, kLines);
        if (which == kL2Hit) {
            for (size_t i = 0; i < kLines; i++) __asm__ volatile("prfm pldl2keep, [%0]" : : "r"(base + w.at[i]));
            const u64 from = armGetSystemTick();
            while (armGetSystemTick() - from < 192) {}  /* 10 us: they have all come */
            const u64 t0 = Now();
            Walk(base, w.at, kLines);
            return Ns(Now() - t0) / kLines;
        }
        const size_t k = kGroup[which];
        const u64 t0 = Now();
        Groups(base, w.at, kLines, k, which >= kAsk6);
        return Ns(Now() - t0) / double(kLines / k);
    }
    static u64 flag;
    std::optional<Uncached> uncached;
    u64 mem = reinterpret_cast<u64>(w.own);
    if (which != kCachedPublish) {
        if (!w.uncached || !uncached.emplace(w.uncached).on) return -1;
        mem = reinterpret_cast<u64>(w.uncached);
        for (size_t i = 0; i < kFew; i++) Touch(mem + (w.at[i] &= kUncached - 1));  /* (the addresses' translations) */
    } else DropAll(mem, w.at, kFew);
    const u64 t0 = Now();
    for (size_t i = 0; i < kFew; i++) {
        const u64 p = mem + w.at[i];
        if (which == kUncachedRead) { Walk(mem, w.at + i, 1); __asm__ volatile("dsb sy" ::: "memory"); continue; }
        __asm__ volatile("stp xzr, xzr, [%0]\n stp xzr, xzr, [%0, #16]\n stp xzr, xzr, [%0, #32]\n stp xzr, xzr, [%0, #48]" : : "r"(p) : "memory");
        if (which == kUncachedPublish) __asm__ volatile("dmb ishst\n str %1, %0" : "=m"(flag) : "r"(p) : "memory");
        else {
            if (which == kCachedPublish) Clean(reinterpret_cast<const void*>(p));
            __asm__ volatile("dsb sy" ::: "memory");
        }
    }
    return Ns(Now() - t0) / double(kFew);
}

/* 24 ms, a frame and a half: a piece of some 13 us about every 150, asleep in between; then until main's and draw's runs are known. */
void Slice(Work& w) {
    constexpr u64 kSpan = 24 * 19200, kSettle = 60 * 19200;
    PickBlocks(w);
    if (w.slices % 16 == 0 && g_setup.thread) w.thread[0] = g_setup.thread("Main XThread"), w.thread[1] = g_setup.thread("XT@");
    w.slices++;
    const auto Poll = [&](int i) { return w.runs[i].Ask(double(armGetSystemTick()), ThreadTicks(w.thread[i])); };
    for (int i = 0; i < 2; i++) w.runs[i].Start(ThreadTicks(w.thread[i]));
    w.samples.clear();
    const int half = g_setup.half() != 0;
    const u64 start = armGetSystemTick();
    bool settled[2] = {}, steady = true;
    /* the first run's beginning is before the slice; a run is known when it ends, so every sample waits for the next end after it */
    for (unsigned n = 0; armGetSystemTick() - start < kSpan; n++) {
        svcSleepThread(s64(50000 + w.rng.next() % 150000));
        Poll(0), Poll(1);
        const unsigned r = w.block[0] && w.block[1] ? n & 1 : w.block[1] ? 1 : 0;
        const u64 base = w.block[r];
        if (!base || !Usable(w, base)) continue;
        const bool other = n % 8 >= 6;  /* two pieces of eight: one in each rank */
        const u64 own0 = ThreadTicks(w.self), t = armGetSystemTick();
        double ns, t0 = 0, t1 = 0;
        const unsigned which = unsigned(w.extra + w.slices) % kExtras;  /* (the slices: every kind meets both ranks) */
        if (other) ns = AskExtra(w, which, base), w.extra++;
        else {
            PickLines(w.at, kPiece, w.rng);
            DropAll(base, w.at, kPiece);
            Warm(w.at, kPiece);
            const u64 a = Now();
            Walk(base, w.at, kPiece);
            const u64 b = Now();
            t0 = double(a), t1 = double(b), ns = Ns(b - a) / kPiece;
        }
        const u64 wall = armGetSystemTick() - t, own = ThreadTicks(w.self) - own0;
        w.pieces++;
        /* the thread's own time against the clock's: somebody else had the core for more than 2 us of it */
        if (own + 38 < wall) { w.cut++; continue; }
        if ((g_setup.half() != 0) != half) { steady = false; break; }
        if (other) { if (ns >= 0) w.half[half].extra[which].add(ns); continue; }
        w.half[half].trip[r].add(ns);
        w.samples.push_back({t0, t1, float(ns), 0, 0, uint8_t(r)});
    }
    if (!steady || !w.clock.scale || w.samples.empty()) return;
    const double last = w.samples.back().t1;
    for (const u64 from = armGetSystemTick(); armGetSystemTick() - from < kSettle;) {
        for (int i = 0; i < 2; i++) Poll(i), settled[i] = !w.thread[i] || w.runs[i].Knows(last);
        if (settled[0] && settled[1]) break;
        svcSleepThread(200000);
    }
    for (Sample& s : w.samples) {
        if ((w.thread[0] && !w.runs[0].Knows(s.t1)) || (w.thread[1] && !w.runs[1].Knows(s.t1))) { w.unknown++; continue; }
        s.main = float(w.runs[0].Share(s.t0, s.t1)), s.draw = float(w.runs[1].Share(s.t0, s.t1));
        s.t0 = s.t0 * (625.0 / 12.0) + w.clock.offset, s.t1 = s.t1 * (625.0 / 12.0) + w.clock.offset;
        w.table.Add(s);
    }
}

void TakeFrames(Work& w) {
    for (uint32_t out = g_frame_out.load(std::memory_order_relaxed); out != g_frame_in.load(std::memory_order_acquire); g_frame_out.store(++out, std::memory_order_release))
        if (w.clock.scale) w.table.Add(g_frames[out % kFrames]);
}

/* ---- once, at the start ---- */

/* Two lines at once and one after the other, by where the map says they lie: is the map right, and what does a second row cost? */
void SayPairs(Work& w, const char* when) {
    static const char* const kKind[kPairKinds] = {"one row", "one bank, two rows", "two banks of a channel", "two channels"};
    static uint32_t pairs[256][2];
    PickBlocks(w);
    for (unsigned r = 0; r < 2; r++) {
        const u64 base = w.block[r];
        std::vector<Run> run;
        if (g_physical && base) Ask(run, base, base + kBlock);
        if (run.empty()) continue;  /* without the address the map says nothing */
        for (int kind = 0; kind < kPairKinds; kind++) {
            PickPairs(PairKind(kind), run[0].pa, pairs, 256, w.rng);
            double ns[2];
            for (int together = 0; together < 2; together++) {
                float t[24];
                size_t n = 0;
                for (; n < 24 && Usable(w, base); n++) {
                    DropAll(base, pairs[0], 512);
                    Warm(pairs[0], 512);
                    const u64 t0 = Now();
                    Pairs(base, pairs, 256, together);
                    t[n] = float(Ns(Now() - t0) / 256);
                    svcSleepThread(500000);
                }
                std::sort(t, t + n);
                ns[together] = n ? t[n / 2] : -1;
            }
            Say("%s, rank %u, two lines in %s: %.0f ns at once, %.0f ns one after the other", when, r, kKind[kind], ns[1], ns[0]);
        }
    }
}

/*
 * The A57's manual says that the L2 holds whatever an L1 data cache holds, so a line the L2 gives up leaves the L1 too, however often it
 * is read there. 64 lines read all the time for 2 ms, eight times: a group of eight that takes four ticks (208 ns) or more went to the memory.
 */
void SayInclusion(Work& w) {
    uint32_t at[64];
    for (uint32_t i = 0; i < 64; i++) at[i] = i * 64;
    const u64 base = reinterpret_cast<u64>(w.own) + 0x40000;
    u64 lost = 0, reads = 0, time = 0;
    for (int round = 0; round < 8; round++) {
        Walk(base, at, 64), Walk(base, at, 64);
        const u64 start = armGetSystemTick();
        for (u64 now = start; now - start < 2 * 19200;) {
            for (size_t i = 0; i < 64; i += 8) {
                const u64 a = Now();
                Walk(base, at + i, 8);
                const u64 d = Now() - a;
                lost += d >= 4 && d < 60, reads += 8;  /* (60 ticks, 3 us: another thread was on the core) */
            }
            now = armGetSystemTick();
            if (now - start >= 2 * 19200) time += now - start;
        }
        svcSleepThread(3000000);
    }
    Say("64 lines read from the L1 without a pause (%llu reads in %.1f ms): %llu came from the memory again%s", (unsigned long long)reads, Ns(time) / 1e6, (unsigned long long)lost,
        lost ? "" : ": what the L2 drops stays in the L1");
    if (lost) Say("so a line in constant use is lost every %.2f ms", 64 * Ns(time) / 1e6 / double(lost));
}

void Facts(Work& w) {
    SayPairs(w, "at the start");
    /* one load instruction at a steady step */
    constexpr size_t kSpan = 0x40000;
    static const int kSteps[10] = {64, 128, 256, 512, 1024, 1840, 2048, 4096, -64, -1840};
    for (const int step : kSteps) {
        double ns[2] = {};
        for (int n = 0; n < 24; n++) {
            u8* const p = w.own + size_t(n % 8) * kSpan;
            for (size_t i = 0; i < kSpan; i += 64) Drop(p + i);
            Touch(reinterpret_cast<u64>(p + kSpan - 64));
            const u64 at = reinterpret_cast<u64>(step > 0 ? p : p + kSpan - 4096);
            const u64 t0 = Now();
            Steps(at, step, 8);
            const u64 t1 = Now();
            Steps(at + u64(8 * ptrdiff_t(step)), step, 32);
            const u64 t2 = Now();
            ns[0] += Ns(t1 - t0) / 8, ns[1] += Ns(t2 - t1) / 32;
        }
        Say("one load at a step of %d: %.0f ns each over the first 8, %.0f ns over the next 32", step, ns[0] / 24, ns[1] / 24);
        svcSleepThread(1000000);
    }
    /* does a trip cost more when the line it pushes out has to be written back? */
    u8* const fill = static_cast<u8*>(memalign(kBlock, 2 * kBlock));
    if (!fill) return;
    double ns[2];
    for (int dirty = 0; dirty < 2; dirty++) {
        float t[12];
        for (float& x : t) {
            PickLines(w.at, kPieceMax, w.rng);
            DropAll(reinterpret_cast<u64>(w.own), w.at, kPieceMax);
            for (size_t i = 0; i < 2 * kBlock; i += 64) {
                if (dirty) *reinterpret_cast<volatile u64*>(fill + i) = i;
                else Touch(reinterpret_cast<u64>(fill + i));
            }
            Warm(w.at, kPieceMax);
            const u64 t0 = Now();
            Walk(reinterpret_cast<u64>(w.own), w.at, kPieceMax);
            x = float(Ns(Now() - t0) / kPieceMax);
            for (size_t i = 0; dirty && i < 2 * kBlock; i += 64) Clean(fill + i);
            Sync();
            svcSleepThread(1000000);
        }
        std::sort(t, t + 12);
        ns[dirty] = t[6];
    }
    free(fill);
    Say("a trip with the L2 full of clean lines: %.0f ns, of written ones: %.0f ns", ns[0], ns[1]);
}

/* ---- the report ---- */

void SayHalf(const Work& w, int k) {
    const Half& h = w.half[k];
    if (!h.trip[0].n && !h.trip[1].n) return;
    const char* const name = k ? "A/B off half" : "as shipped";
    for (unsigned r = 0; r < 2; r++)
        if (h.trip[r].n)
            Say("%s: a trip to rank %u %.0f ns (half of them under %.0f, a tenth over %.0f; %llu pieces)", name, r, h.trip[r].mean(), h.trip[r].at(0.5), h.trip[r].at(0.9),
                (unsigned long long)h.trip[r].n);
    char line[300];
    for (const auto& [from, to] : {std::pair<int, int>{0, kUncachedRead}, {kUncachedRead, kExtras}}) {
        int at = snprintf(line, sizeof(line), "%s, ns (the mean | half of them under):", name);
        for (int i = from; i < to && at < int(sizeof(line)) - 70; i++)
            if (h.extra[i].n) at += snprintf(line + at, sizeof(line) - size_t(at), " %s %.0f | %.0f;", kExtraName[i], h.extra[i].mean(), h.extra[i].at(0.5));
        Say("%s", line);
    }
}
void SayPasses(const Work& w, int k) {
    if (!w.table.frames[k]) return;
    const Pass* const p = w.table.pass[k];
    uint16_t order[kLabels];
    size_t n = 0;
    for (size_t i = 0; i < kLabels; i++) if (p[i].time > 0) order[n++] = uint16_t(i);
    std::sort(order, order + n, [&](uint16_t a, uint16_t b) { return p[a].time > p[b].time; });
    const char* const name = k ? "A/B off half" : "as shipped";
    Say("%s, %llu frames, by what the GPU did: ms a frame | ns a trip, rank 0, rank 1 | main running, draw running | pieces", name, (unsigned long long)w.table.frames[k]);
    for (size_t i = 0; i < n && i < 18; i++) {
        const Pass& x = p[order[i]];
        const double all = std::max(1u, x.samples());
        Say("  %6.3f | %4.0f %4.0f %4.0f | %3.0f %% %3.0f %% | %5u  %.56s", x.time / 1e6 / double(w.table.frames[k]), x.ns(), x.n[0] ? x.lat[0] / x.n[0] : 0, x.n[1] ? x.lat[1] / x.n[1] : 0,
            100 * x.main / all, 100 * x.draw / all, x.samples(), order[i] == kIdleLabel ? "(nothing of ours)" : g_named[order[i]].load(std::memory_order_acquire) ? g_names[order[i]] : "?");
    }
    for (int d = 0; d < 2; d++) {
        const PassTable::Overlap o = w.table.Of(k, d);
        Say("%s: the %s thread runs %.0f %% of the time, where a trip costs %.0f ns; %.0f over all the time; %.0f if it ran in the cheapest passes", name, d ? "draw" : "main", 100 * o.busy, o.now, o.even, o.best);
    }
}

void Main(void*) {
    std::unique_ptr<Work> work(new (std::nothrow) Work);
    if (!work) return Say("no memory");
    Work& w = *work;
    w.self = threadGetCurHandle();
    w.own = static_cast<u8*>(memalign(kBlock, kBlock));
    w.uncached = static_cast<u8*>(memalign(kUncached, kUncached));
    if (!w.own) return Say("no memory");
    memset(w.own, 0, kBlock);
    SayPlaces(true);
    Facts(w);
    if (!ReadGpu(w.raw0, w.cpu0)) Say("the GPU's clock: no answer, so nothing by pass");
    const u64 second = armGetSystemTickFreq(), start = armGetSystemTick();
    u64 next = start + 30 * second;
    int reports = 0;
    for (;;) {
        /* a time of no fixed length, so that the slices meet every part of a frame; the frames are taken every 50 ms all the while */
        const u64 pause = g_setup.period_ms / 2 + w.rng.next() % u64(g_setup.period_ms);
        for (u64 ms = 0; ms < pause; ms += 50) svcSleepThread(s64(std::min<u64>(50, pause - ms)) * 1000000), TakeFrames(w);
        Slice(w);
        TakeFrames(w);
        const u64 now = armGetSystemTick();
        if (!w.clock.scale && w.raw0 && now - start > 5 * second) {
            u64 raw = 0;
            double cpu = 0;
            if (ReadGpu(raw, cpu) && w.clock.Set(w.raw0, w.cpu0, raw, cpu)) Say("the GPU's clock runs with ours: its count x %.4f, %+.3f ms", w.clock.scale, w.clock.offset / 1e6);
            else Say("the GPU's clock does not run with ours (%llu in %.0f ns): nothing by pass", (unsigned long long)(raw - w.raw0), cpu - w.cpu0), w.raw0 = 0;
        }
        if (now < next) continue;
        next = now + 30 * second;
        for (int k = 0; k < 2; k++) SayHalf(w, k);
        if (reports++ % 2) for (int k = 0; k < 2; k++) SayPasses(w, k);
        if (reports == 2 || reports == 10) SayPlaces(false), SayPairs(w, "in play"), SayInclusion(w);
        Say("%llu slices on core %d; %llu pieces, %llu cut by another thread, %llu with main or draw not known; %llu met a pass, %llu did not; no idle block in rank 0 %llu times, rank 1 %llu",
            (unsigned long long)w.slices, g_core, (unsigned long long)w.pieces, (unsigned long long)w.cut, (unsigned long long)w.unknown, (unsigned long long)w.table.matched, (unsigned long long)w.table.lost, (unsigned long long)w.no_block[0], (unsigned long long)w.no_block[1]);
    }
}

}  // namespace

extern "C" void RexMemWhereStart(const RexMemWhereSetup* setup) {
    if (!setup || setup->period_ms <= 0 || !setup->half || !setup->emit || g_setup.period_ms) return;
    g_setup = *setup;
    g_setup.period_ms = std::clamp(setup->period_ms, 100, 5000);
    g_frames = new (std::nothrow) Frame[kFrames];
    if (!g_frames) return;
    u64 cores = 0;
    svcGetInfo(&cores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
    g_core = (cores & 8) ? 3 : -2;
    Result rc = threadCreate(&g_thread, Main, nullptr, nullptr, 0x10000, 0x2C, g_core);
    if (R_FAILED(rc) && g_core == 3) rc = threadCreate(&g_thread, Main, nullptr, nullptr, 0x10000, 0x2C, g_core = -2);
    if (R_FAILED(rc) || R_FAILED(threadStart(&g_thread))) return Say("the probe's thread could not be started");
    g_on.store(true, std::memory_order_release);
}

extern "C" void RexMemWhereMap(const RexMemWhereSetup* setup, bool pieces) {
    if (!setup || !setup->emit || g_on.load(std::memory_order_acquire)) return;  /* (the probe's thread says it itself) */
    g_setup = *setup;
    g_setup.period_ms = 0;
    SayPlaces(pieces);
}

extern "C" bool RexMemWhereOn(void) { return g_on.load(std::memory_order_acquire); }

extern "C" void RexMemWhereFrame(uint64_t seq, int half, const uint64_t* ns, const uint32_t* labels, uint32_t marks, const char* (*name)(uint32_t label, size_t* length)) {
    if (!g_on.load(std::memory_order_acquire)) return;
    const uint32_t in = g_frame_in.load(std::memory_order_relaxed);
    if (in - g_frame_out.load(std::memory_order_acquire) >= kFrames) return;  /* the probe's thread is behind: the frame is left out */
    Frame& f = g_frames[in % kFrames];
    f.seq = seq, f.half = half != 0, f.marks = std::min<uint32_t>(marks, kMarks);
    double latest = 0;
    for (uint32_t i = 0; i < f.marks; i++) {
        const uint32_t l = std::min<uint32_t>(labels[i], kLabels - 1);
        f.ns[i] = latest = std::max(latest, double(ns[i])), f.label[i] = uint16_t(l);
        if (!g_named[l].load(std::memory_order_relaxed)) {
            size_t length = 0;
            const char* const text = name(labels[i], &length);
            memcpy(g_names[l], text, std::min(length, kNameBytes - 1));
            g_named[l].store(1, std::memory_order_release);
        }
    }
    g_frame_in.store(in + 1, std::memory_order_release);
}

#endif /* __SWITCH__ */
