/*
 * What a trip to the memory costs, and where in the DRAM things lie: the arithmetic of the probe renut_mem_where (port 1540;
 * mem_where_switch.cpp has the part that touches the hardware). Apart, so that tools/tests/mem_where_test.cpp can drive it against a
 * simulated memory and simulated frames.
 *
 * The DRAM's map. The Switch's memory controller is set up by its boot code; the values are public (hekate, bdk/mem/sdram_config.inl:
 * mc_emem_adr_cfg = 2 ranks, channel mask 0xFFFF2400, bank masks 0x6E574400, 0x39722800, 0x4B9C1000): the channel and each bit of the
 * bank number are the parity of the offset's bits under a mask. No mask but the channel's has bit 31, so the two ranks are the two
 * halves of the 4 GB: every rank has eight banks a channel of its own. Read (from the masks), not documented: the probe's pairs say
 * whether it is so. A second row in a bank costs a precharge and an activate more than a line of the open row.
 */
#ifndef REX_CORE_MEM_WHERE_RULE_H
#define REX_CORE_MEM_WHERE_RULE_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace rex::where {

constexpr uint64_t kDramBase = 0x80000000ull;
constexpr size_t kLine = 64, kBlock = 0x200000;

struct DramPlace {
    uint8_t channel, bank, rank;
};
constexpr unsigned Parity(uint64_t v) {
    v ^= v >> 32, v ^= v >> 16, v ^= v >> 8, v ^= v >> 4, v ^= v >> 2, v ^= v >> 1;
    return unsigned(v & 1);
}
constexpr DramPlace PlaceOf(uint64_t pa, uint64_t rank_size) {
    const uint64_t at = pa - kDramBase;
    return {uint8_t(Parity(at & 0xFFFF2400u)),
            uint8_t(Parity(at & 0x6E574400u) | Parity(at & 0x39722800u) << 1 | Parity(at & 0x4B9C1000u) << 2),
            uint8_t(rank_size && at >= rank_size ? 1 : 0)};
}

/* A piece of the address space whose physical memory is in one piece too. */
struct Run {
    uint64_t va, pa, size;
};
/* Appends a piece (ascending addresses), joined with the last one where both sides go on. */
inline void AddRun(std::vector<Run>& runs, uint64_t va, uint64_t pa, uint64_t size) {
    if (!size) return;
    if (!runs.empty() && runs.back().va + runs.back().size == va && runs.back().pa + runs.back().size == pa) runs.back().size += size;
    else runs.push_back({va, pa, size});
}
/* The bytes of [lo, hi) in each rank; what no run covers counts nowhere. */
inline void RankBytes(const std::vector<Run>& runs, uint64_t lo, uint64_t hi, uint64_t rank_size, uint64_t out[2]) {
    out[0] = out[1] = 0;
    for (const Run& r : runs) {
        const uint64_t a = std::max(lo, r.va), b = std::min(hi, r.va + r.size);
        if (a >= b) continue;
        const uint64_t p = r.pa + (a - r.va), q = p + (b - a), edge = kDramBase + rank_size;
        out[0] += p < edge ? std::min(q, edge) - p : 0;
        out[1] += q > edge ? q - std::max(p, edge) : 0;
    }
}
/* 2 MB of [lo, hi) that are one physical 2 MB block in this rank, the nearest to the middle; 0: none. */
inline uint64_t PickBlock(const std::vector<Run>& runs, uint64_t lo, uint64_t hi, unsigned rank, uint64_t rank_size) {
    uint64_t best = 0, best_far = ~uint64_t(0);
    const uint64_t middle = lo + (hi > lo ? hi - lo : 0) / 2;
    for (const Run& r : runs) {
        if ((r.va ^ r.pa) & (kBlock - 1)) continue;
        const uint64_t a = (std::max(lo, r.va) + kBlock - 1) & ~uint64_t(kBlock - 1), b = std::min(hi, r.va + r.size) & ~uint64_t(kBlock - 1);
        if (a >= b) continue;
        /* a run may cross the ranks' edge: only the part in the wanted one */
        const uint64_t edge = r.va + (kDramBase + rank_size - std::min(kDramBase + rank_size, r.pa));
        const uint64_t c = rank ? std::max(a, (edge + kBlock - 1) & ~uint64_t(kBlock - 1)) : a, d = rank ? b : std::min(b, edge & ~uint64_t(kBlock - 1));
        if (c >= d || PlaceOf(r.pa + (c - r.va), rank_size).rank != rank) continue;
        const uint64_t at = std::clamp(middle & ~uint64_t(kBlock - 1), c, d - kBlock);
        const uint64_t apart = at > middle ? at - middle : middle - at;
        if (apart < best_far) best = at, best_far = apart;
    }
    return best;
}

struct Rng {
    uint64_t x = 0x9E3779B97F4A7C15ull;
    uint64_t next() {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        return x * 0x2545F4914F6CDD1Dull >> 16;
    }
};

/* n (at most 2,048) lines of a 2 MB block in random order, no two in one set of the 2 MB, 16-way L2: they do not push each other out. */
inline void PickLines(uint32_t* offsets, size_t n, Rng& rng) {
    uint64_t taken[32] = {};
    for (size_t i = 0; i < n;) {
        const uint32_t set = uint32_t(rng.next() & 2047);
        if (taken[set >> 6] >> (set & 63) & 1) continue;
        taken[set >> 6] |= uint64_t(1) << (set & 63);
        offsets[i++] = uint32_t((rng.next() & 15) << 17 | set << 6);
    }
}

/* Two lines asked for together: in one row, in two rows of one bank, in two banks of one channel, in the two channels. */
enum PairKind { kSameRow, kSameBank, kOtherBank, kOtherChannel, kPairKinds };
inline bool IsPair(PairKind kind, uint64_t pa, uint64_t pb) {
    const DramPlace a = PlaceOf(pa, 0), b = PlaceOf(pb, 0);
    const bool one_granule = pa >> 10 == pb >> 10, apart = (pa ^ pb) >> 15 != 0;  /* 32 KB apart: never one row, whatever the columns */
    switch (kind) {
        case kSameRow: return one_granule && pa != pb;
        case kSameBank: return apart && a.channel == b.channel && a.bank == b.bank;
        case kOtherBank: return apart && a.channel == b.channel && a.bank != b.bank;
        case kOtherChannel: return apart && a.channel != b.channel;
        default: return false;
    }
}
/* n pairs inside a 2 MB block (its physical address: only bits above the block, they change nothing in a comparison), no line twice. */
inline void PickPairs(PairKind kind, uint64_t block_pa, uint32_t (*pairs)[2], size_t n, Rng& rng) {
    std::vector<uint8_t> used(kBlock / kLine);
    for (size_t i = 0; i < n;) {
        const uint32_t a = uint32_t(rng.next() % (kBlock / kLine)) * kLine;
        const uint32_t b = kind == kSameRow ? (a & ~1023u) | (uint32_t(rng.next() & 15) << 6) : uint32_t(rng.next() % (kBlock / kLine)) * kLine;
        if (a == b || used[a / kLine] || used[b / kLine] || !IsPair(kind, block_pa + a, block_pa + b)) continue;
        used[a / kLine] = used[b / kLine] = 1;
        pairs[i][0] = a, pairs[i][1] = b, i++;
    }
}

/* Nanoseconds in steps of 10, up to 2.55 us. */
struct Spread {
    uint32_t bin[256] = {};
    double sum = 0;
    uint64_t n = 0;
    void add(double ns) {
        if (!(ns >= 0)) return;
        bin[std::min<size_t>(size_t(ns / 10), 255)]++, sum += ns, n++;
    }
    double mean() const { return n ? sum / double(n) : 0; }
    /* the value a share q of them stays under */
    double at(double q) const {
        uint64_t left = uint64_t(q * double(n));
        for (size_t i = 0; i < 256; i++) {
            if (left < bin[i]) return 10 * (double(i) + (double(left) + 0.5) / double(bin[i]));
            left -= bin[i];
        }
        return n ? 2560 : 0;
    }
};

/*
 * The GPU's clock against the processor's. Both count the same crystal; nvservices hands out the GPU's counter as it is (in steps the
 * GPU takes for nanoseconds: 384/625 of a real one) or in real ones. Two readings some seconds apart say which.
 */
struct GpuClock {
    double scale = 0;    /* 0: not known */
    double offset = 0;   /* GPU nanoseconds (as deko3d's dkTimestampToNs gives them) less the processor's */
    bool Set(uint64_t raw0, double cpu0_ns, uint64_t raw1, double cpu1_ns) {
        scale = 0;
        if (cpu1_ns - cpu0_ns < 1e8 || raw1 <= raw0) return false;
        const double rate = double(raw1 - raw0) / (cpu1_ns - cpu0_ns);
        if (std::fabs(rate - 1) < 0.002) scale = 1;
        else if (std::fabs(rate - 0.6144) < 0.002) scale = 625.0 / 384.0;
        else return false;
        offset = double(raw1) * scale - cpu1_ns;
        return true;
    }
};

/*
 * When another thread ran. The kernel adds to a thread's time only when it takes it off its core (Atmosphere's kern_svc_info.cpp: the
 * running part is added for the asking thread alone), so the time of a thread at work on another core stands still and then jumps by
 * the length of the run that has just ended. Asked often enough, the jumps give the runs back.
 */
class Runs {
public:
    void Start(uint64_t ran) { ran_ = ran, runs_.clear(), last_ = -1; }
    /* asked at 't' (ticks); true: a run has ended since the last question */
    bool Ask(double t, uint64_t ran) {
        if (ran <= ran_) return false;
        const double from = t - double(ran - ran_);
        runs_.push_back({runs_.empty() ? from : std::max(from, runs_.back().to), t});
        ran_ = ran, last_ = t;
        return true;
    }
    /* What is before the last end of a run is known; after it the thread may be running or not. */
    bool Knows(double t) const { return t <= last_; }
    /* the share of [t0, t1] in which it ran */
    double Share(double t0, double t1) const {
        double sum = 0;
        for (const Run1& r : runs_) sum += std::max(0.0, std::min(t1, r.to) - std::max(t0, r.from));
        return t1 > t0 ? sum / (t1 - t0) : 0;
    }

private:
    struct Run1 {
        double from, to;
    };
    std::vector<Run1> runs_;
    uint64_t ran_ = 0;
    double last_ = -1;
};

/* A timed piece of the probe's own reading: when (GPU nanoseconds), ns a trip, and how much of it main and draw were running (0 to 1). */
struct Sample {
    double t0, t1;
    float ns, main, draw;
    uint8_t rank;
};

constexpr size_t kMarks = 2048, kLabels = 192, kNameBytes = 56;
constexpr uint32_t kIdleLabel = 0; /* gpu_profile's "(list end)": nothing of ours on the GPU until the next mark */

/* A frame's marks as gpu_profile has them: from ns[i] to ns[i + 1] the GPU did label[i]'s work. */
struct Frame {
    uint64_t seq = 0;
    uint32_t marks = 0;
    uint8_t half = 0;
    double ns[kMarks];
    uint16_t label[kMarks];
};

struct Pass {
    double time = 0;           /* ns of GPU time */
    double lat[2] = {};        /* sums of ns a trip, by rank */
    uint32_t n[2] = {};
    double main = 0, draw = 0; /* sums of the shares */
    uint32_t samples() const { return n[0] + n[1]; }
    double ns() const { return samples() ? (lat[0] + lat[1]) / samples() : 0; }
};

/* Samples (in the order of time) meet the frames that come some ms later. */
class PassTable {
public:
    Pass pass[2][kLabels];
    uint64_t frames[2] = {}, matched = 0, lost = 0;

    void Add(const Sample& s) {
        if (pending_.size() >= 8192) pending_.erase(pending_.begin(), pending_.begin() + 4096), lost += 4096;
        pending_.push_back(s);
    }
    void Add(const Frame& f) {
        if (f.marks < 2 || f.half > 1) return;
        const double first = f.ns[0], last = f.ns[f.marks - 1];
        const bool follows = have_ && f.seq == seq_ + 1 && first >= last_;
        Pass* const to = pass[f.half];
        size_t k = 0;
        for (; k < pending_.size(); k++) {
            const Sample& s = pending_[k];
            const double t = (s.t0 + s.t1) / 2;
            if (t >= last) break;
            uint32_t label = kIdleLabel;
            if (t >= first) label = f.label[std::upper_bound(f.ns, f.ns + f.marks, t) - f.ns - 1];
            else if (!follows || t < last_) { lost++; continue; }
            Pass& p = to[std::min<uint32_t>(label, kLabels - 1)];
            p.lat[s.rank & 1] += s.ns, p.n[s.rank & 1]++, p.main += s.main, p.draw += s.draw;
            matched++;
        }
        pending_.erase(pending_.begin(), pending_.begin() + ptrdiff_t(k));
        for (uint32_t i = 0; i + 1 < f.marks; i++)
            if (f.ns[i + 1] > f.ns[i]) to[std::min<uint32_t>(f.label[i], kLabels - 1)].time += f.ns[i + 1] - f.ns[i];
        if (follows) to[kIdleLabel].time += first - last_;
        frames[f.half]++;
        have_ = true, seq_ = f.seq, last_ = last;
    }

    /*
     * The trip's price where main (or draw) runs, evenly over the time, and if it ran in the GPU's cheapest passes. A pass takes at most
     * all of its own time. That is what moving the two against each other could give at best.
     */
    struct Overlap {
        double even = 0, now = 0, best = 0, busy = 0;
    };
    Overlap Of(int half, bool draw) const {
        struct Row { double ns, time, busy; };
        std::vector<Row> rows;
        double time = 0, even = 0, now = 0, busy = 0;
        for (const Pass& p : pass[half]) {
            if (!p.samples() || p.time <= 0) continue;
            const double b = p.time * std::min(1.0, (draw ? p.draw : p.main) / p.samples());
            rows.push_back({p.ns(), p.time, b});
            time += p.time, even += p.time * p.ns(), now += b * p.ns(), busy += b;
        }
        Overlap o;
        if (time <= 0 || busy <= 0) return o;
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.ns < b.ns; });
        double left = busy, sum = 0;
        for (const Row& r : rows) {
            const double take = std::min(left, r.time);
            sum += take * r.ns, left -= take;
            if (left <= 0) break;
        }
        o.even = even / time, o.now = now / busy, o.best = sum / busy, o.busy = busy / time;
        return o;
    }

private:
    std::vector<Sample> pending_;
    bool have_ = false;
    uint64_t seq_ = 0;
    double last_ = 0;
};

}  // namespace rex::where

#endif
