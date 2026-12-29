/**
 * @file    gpu/d3d/kept_headers_rule.h
 * @brief   What the game's bound textures and buffers need at a setter: their kept shadow headers, and the bind count in the object's
 *          first word. No dependencies: tools/tests/kept_headers_test.cpp checks it on the PC.
 *
 * tabletennis-nx (2026-12-29): XDK 2.0.2417's object: Common at +0 (references in the low byte, the type in bits 16-18, the binds in
 * bits 19-23), the fence at +4; a texture's six fetch words at +16, a buffer's two address words at +12. All big-endian.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

namespace renut::gpu::native {

// What an entry is of, in the two low bits of its key (a header lies on whole words).
enum class KeptKind : uint32_t { kTexture = 1, kIndices = 2, kVertices = 3 };

// A header's words that its shadow is made of, as they lie in guest memory.
struct HeaderImage {
  uint64_t word[3];
  bool operator==(const HeaderImage &) const = default;
};

template <class T>
[[gnu::always_inline]] inline T RawAt(const uint8_t *at) {
  T v;
  std::memcpy(&v, at, sizeof(v));
  return v;
}

// 'header': the game's object.
template <KeptKind kKind>
[[gnu::always_inline]] inline HeaderImage ImageOf(const uint8_t *header) {
  if constexpr (kKind == KeptKind::kTexture)
    return {{RawAt<uint64_t>(header + 16), RawAt<uint64_t>(header + 24), RawAt<uint64_t>(header + 32)}};
  if constexpr (kKind == KeptKind::kIndices)  // (Common's top bit: 32-bit indices)
    return {{RawAt<uint64_t>(header + 12), uint64_t(header[0] >> 7), 0}};
  return {{RawAt<uint64_t>(header + 12), 0, 0}};
}
// The same of the shadow, which has Renut's layout: a texture's words at +28, a buffer's at +24; its Common is made of the top bit.
template <KeptKind kKind>
[[gnu::always_inline]] inline HeaderImage ImageOfShadow(const uint8_t *shadow) {
  if constexpr (kKind == KeptKind::kTexture)
    return {{RawAt<uint64_t>(shadow + 28), RawAt<uint64_t>(shadow + 36), RawAt<uint64_t>(shadow + 44)}};
  if constexpr (kKind == KeptKind::kIndices)
    return {{RawAt<uint64_t>(shadow + 24), uint64_t(shadow[0] >> 7), 0}};
  return {{RawAt<uint64_t>(shadow + 24), 0, 0}};
}

// The shadows in use, two to a line: the object's address and kind, its shadow, and the words the shadow holds. While an entry has a key the
// shadow holds these words. So a setter that finds the object's words here has nothing to copy and does not look at the shadow.
// Written under the caller's lock; read without it by the setters' thread. Another thread only ever takes a key away (Forget).
struct KeptHeader {
  uint32_t key;
  uint32_t shadow;
  HeaderImage image;
};
struct alignas(64) KeptSet {
  KeptHeader way[2];
};
static_assert(sizeof(KeptSet) == 64);

struct KeptHeaders {
  static constexpr uint32_t kSetBits = 11;
  KeptSet set[1u << kSetBits];

  static uint32_t KeyOf(uint32_t va, KeptKind kind) { return va | uint32_t(kind); }
  // (The game's headers lie on 16 bytes, in runs: the product spreads them.)
  [[gnu::always_inline]] static uint32_t SetOf(uint32_t key) { return ((key >> 4) * 0x9E3779B1u) >> (32 - kSetBits); }
  [[gnu::always_inline]] static uint32_t KeyIn(const KeptHeader &k) { return __atomic_load_n(&k.key, __ATOMIC_RELAXED); }

  // The entry of 'key', or null.
  [[gnu::always_inline]] const KeptHeader *Find(uint32_t key) const {
    const KeptSet &s = set[SetOf(key)];
    if (KeyIn(s.way[0]) == key) [[likely]]
      return &s.way[0];
    return KeyIn(s.way[1]) == key ? &s.way[1] : nullptr;
  }
  // The shadow, when it holds 'image'; 0: the caller has to fill it.
  template <KeptKind kKind>
  [[gnu::always_inline]] uint32_t Shadow(uint32_t key, const HeaderImage &image) const {
    const KeptHeader *const k = Find(key);
    if (!k) [[unlikely]]
      return 0;
    uint64_t other = k->image.word[0] ^ image.word[0];
    if constexpr (kKind != KeptKind::kVertices)
      other |= k->image.word[1] ^ image.word[1];
    if constexpr (kKind == KeptKind::kTexture)
      other |= k->image.word[2] ^ image.word[2];
    return other ? 0 : k->shadow;
  }
  // Under the lock: the entry made or made anew. A full set's second entry goes back to the first's place, whose own goes.
  void Keep(uint32_t key, uint32_t shadow, const HeaderImage &image) {
    KeptSet &s = set[SetOf(key)];
    KeptHeader *k = const_cast<KeptHeader *>(Find(key));
    if (!k)
      k = !KeyIn(s.way[0]) ? &s.way[0] : &s.way[1];
    if (KeyIn(*k) && KeyIn(*k) != key) {
      const KeptHeader second = s.way[1];
      Take(s.way[0]);
      s.way[0].shadow = second.shadow;
      s.way[0].image = second.image;
      __atomic_store_n(&s.way[0].key, second.key, __ATOMIC_RELEASE);
    }
    Take(*k);
    k->shadow = shadow;
    k->image = image;
    __atomic_store_n(&k->key, key, __ATOMIC_RELEASE);
  }
  // Under the lock, before the shadow's words are written: the entry of 'key' goes.
  void Forget(uint32_t key) {
    if (const KeptHeader *const k = Find(key))
      Take(const_cast<KeptHeader &>(*k));
  }

 private:
  static void Take(KeptHeader &k) {
    __atomic_store_n(&k.key, 0u, __ATOMIC_RELAXED);
    std::atomic_thread_fence(std::memory_order_release);
  }
};

// One bind more on the object at 'header': 8 on the byte that holds the binds (its top five bits) and the type. The setters' thread alone
// writes that byte; the references' byte beside it, which other threads count, is not touched. False, and nothing done: the count would run
// over into the next byte.
[[gnu::always_inline]] inline bool CountBind(uint8_t *header) {
  const uint32_t now = uint32_t(header[1]) + 8;
  if (now > 0xFF) [[unlikely]]
    return false;
  header[1] = uint8_t(now);
  return true;
}

inline constexpr uint32_t kOneBind = 0x80000;
inline constexpr uint32_t kBindsAndReferences = 0x00F800FF;

// One bind less, and the object's fence 'fence' (as it lies in guest memory): both words in one store, so whoever sees the count sees the
// fence. The count's new word (host order). Needs an object on 8 bytes (BothInOne).
[[gnu::always_inline]] inline bool BothInOne(uint32_t va) { return (va & 7) == 0; }
[[gnu::always_inline]] inline uint32_t CountUnbind(uint8_t *header, uint32_t fence) {
#if defined(__SWITCH__)
  uint64_t raw;
  uint32_t now, failed;
  __asm__ __volatile__(
      "1: ldxr %[raw], %[both]\n"
      "   rev %w[now], %w[raw]\n"
      "   sub %w[now], %w[now], #0x80, lsl #12\n"
      "   rev %w[raw], %w[now]\n"
      "   orr %[raw], %[raw], %[fence], lsl #32\n"
      "   stxr %w[failed], %[raw], %[both]\n"
      "   cbnz %w[failed], 1b\n"
      : [raw] "=&r"(raw), [now] "=&r"(now), [failed] "=&r"(failed), [both] "+Q"(*reinterpret_cast<uint64_t *>(header))
      : [fence] "r"(uint64_t(fence)));
  return now;
#else
  auto *const both = reinterpret_cast<uint64_t *>(header);
  uint64_t raw = __atomic_load_n(both, __ATOMIC_RELAXED);
  uint32_t now;
  do
    now = __builtin_bswap32(uint32_t(raw)) - kOneBind;
  while (!__atomic_compare_exchange_n(both, &raw, uint64_t(fence) << 32 | __builtin_bswap32(now), true, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
  return now;
#endif
}

// One reference more or less on Renut's own object (its count is the second word). False, and nothing done: the first or the last one, which
// the general functions count.
template <bool kUp>
[[gnu::always_inline]] inline bool CountReferenceOf(uint8_t *object) {
  auto *const word = reinterpret_cast<uint32_t *>(object + 4);
#if defined(__SWITCH__)
  uint32_t raw, failed;
  if constexpr (kUp)
    __asm__ goto(
        "1: ldxr %w[raw], %[word]\n"
        "   cbz %w[raw], %l[edge]\n"
        "   rev %w[raw], %w[raw]\n"
        "   add %w[raw], %w[raw], #1\n"
        "   rev %w[raw], %w[raw]\n"
        "   stxr %w[failed], %w[raw], %[word]\n"
        "   cbnz %w[failed], 1b\n"
        : [raw] "=&r"(raw), [failed] "=&r"(failed), [word] "+Q"(*word)::: edge);
  else
    __asm__ goto(
        "1: ldxr %w[raw], %[word]\n"
        "   rev %w[raw], %w[raw]\n"
        "   subs %w[raw], %w[raw], #1\n"
        "   b.eq %l[edge]\n"
        "   rev %w[raw], %w[raw]\n"
        "   stxr %w[failed], %w[raw], %[word]\n"
        "   cbnz %w[failed], 1b\n"
        : [raw] "=&r"(raw), [failed] "=&r"(failed), [word] "+Q"(*word):: "cc" : edge);
  return true;
edge:
  return false;
#else
  uint32_t raw = __atomic_load_n(word, __ATOMIC_RELAXED);
  for (;;) {
    const uint32_t count = __builtin_bswap32(raw);
    if (count == (kUp ? 0u : 1u))
      return false;
    if (__atomic_compare_exchange_n(word, &raw, __builtin_bswap32(kUp ? count + 1 : count - 1), true, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
      return true;
  }
#endif
}

}  // namespace renut::gpu::native
