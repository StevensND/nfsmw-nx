// Beautiful Katamari: the SDK library natives ported from Project Gotham Racing 4's (pgr4-nx) cpu/hot/sdk/ by
// tools/port_natives.py. Written by that tool: do not edit; run it again (tools/port_natives.py --help).
//
// What a ported native is: a hand-written replacement for a function of the XDK library code the two games link
// (the C runtime, Direct3D's XGraphics, XAudio, XAudio2 / XMA). The functions are the same instruction sequence in both
// games apart from the addresses in them (the tool re-checks that: its map pairs every branch and call target of the
// two functions). Each native is PGR4's own, with every guest address replaced by Katamari's (namespace n_<ADDRESS>,
// the calls C::sub_<ADDRESS>, hand.txt's lines); a native or helper that names an address the map has not is left out
// (notes: scratch of the port, tools/tests/port_natives_test.py). Each is asked through banjo::hand::n_S<ADDRESS>::Native,
// which first asks the group switch SdkOn(group) (banjo::renut_gpu::g_katamari_sdk_off: bit g set = group g off; toml key
// katamari_sdk_natives_off: 1 C runtime, 2 maths, 4 printf, 8 XAudio loops, 16 XAudio glue, 32 Direct3D-side).
// Kill switch of the whole set: CMake RENUT_KATAMARI_SDK_NATIVES (ON). OFF: none of the headers is included; the wrappers
// decline and the recompiled originals run.
#pragma once

#include <type_traits>

#include "cpu/banjo_hot_guest.h"  // banjo::hot::GuardBusy

namespace banjo::renut_gpu {
extern int g_katamari_sdk_off;  // -1: not read yet
int KatamariSdkInit();
#if !defined(SSASR_NO_AB)
extern int g_ab_off_plain;  // the in-run A/B's target in its off half (banjo_renut_tuning.cpp); 0: none
#endif
}  // namespace banjo::renut_gpu

namespace banjo::hand {
// The in-run A/B's target 661 (2026-12-17): every ported native declines in its off half (banjo_renut_ab_target = 661).
constexpr int kSdkAbTarget = 661;
[[gnu::always_inline]] inline bool SdkOn(unsigned group) {
#if defined(RENUT_NATIVES_SDK_FIXED_OFF)  // port 1291: as banjo_hand_natives.h's On; bit g set = group g off
  return ((unsigned(RENUT_NATIVES_SDK_FIXED_OFF) >> group) & 1u) == 0u;
#else
#if !defined(SSASR_NO_AB)
  if (::banjo::renut_gpu::g_ab_off_plain == kSdkAbTarget) [[unlikely]] return false;
#endif
  int word = ::banjo::renut_gpu::g_katamari_sdk_off;
  if (word < 0) [[unlikely]] word = ::banjo::renut_gpu::KatamariSdkInit();
  return ((unsigned(word) >> group) & 1u) == 0u;
#endif
}
}  // namespace banjo::hand

#if defined(RENUT_KATAMARI_SDK_NATIVES)

#define PGR4_CRT_ON(k) (::banjo::hand::SdkOn(0u))
#define PGR4M_ON(k) (::banjo::hand::SdkOn(1u))
#define SDKFMT_ON(k) (::banjo::hand::SdkOn(2u))

// Indirect calls of these natives go through the function table, without the per-site cache word (a static in a named
// section, which GCC refuses when inline templates and plain functions of one file both hold one).
#pragma push_macro("PGR4_CALL_VIRTUAL")
#undef PGR4_CALL_VIRTUAL
#define PGR4_CALL_VIRTUAL(fn) REX_CALL_INDIRECT_FUNC(fn)
#pragma push_macro("REX_CALL_INDIRECT_FUNC_AT")
#undef REX_CALL_INDIRECT_FUNC_AT
#define REX_CALL_INDIRECT_FUNC_AT(function, site, x) REX_CALL_INDIRECT_FUNC(x)

// The natives make every store and register write their originals make, also those the generated code marks dead and a
// build may leave out: the guard compares them with the original's statements, which make them all.
#pragma push_macro("REX_DEAD_DEF")
#undef REX_DEAD_DEF
#define REX_DEAD_DEF(reg, statement) statement
#pragma push_macro("REX_DEAD_SAVE")
#undef REX_DEAD_SAVE
#define REX_DEAD_SAVE(statement) statement
#pragma push_macro("REX_DEAD_LR_SAVE")
#undef REX_DEAD_LR_SAVE
#define REX_DEAD_LR_SAVE(statement) statement
#pragma push_macro("REX_CHAIN_STORE")
#undef REX_CHAIN_STORE
#define REX_CHAIN_STORE(statement) statement

#include "cpu/hot/sdk/katamari_sdk_crt_natives.h"  // group 0: C runtime
#include "cpu/hot/sdk/katamari_sdk_audio_natives.h"  // group 3: XAudio sample loops
#include "cpu/hot/sdk/katamari_sdk_audio_c2_natives.h"  // group 3: XAudio sample loops
#include "cpu/hot/sdk/katamari_sdk_audio_c3_natives.h"  // group 3: XAudio sample loops
#include "cpu/hot/sdk/katamari_sdk_audio_g1_natives.h"  // group 4: XAudio glue
#include "cpu/hot/sdk/katamari_sdk_audio_g2_natives.h"  // group 4: XAudio glue
#include "cpu/hot/sdk/katamari_sdk_audio_g3_natives.h"  // group 4: XAudio glue
#include "cpu/hot/sdk/katamari_sdk_d3d_natives.h"  // group 5: Direct3D-side

#pragma pop_macro("REX_CHAIN_STORE")
#pragma pop_macro("REX_DEAD_LR_SAVE")
#pragma pop_macro("REX_DEAD_SAVE")
#pragma pop_macro("REX_DEAD_DEF")
#pragma pop_macro("REX_CALL_INDIRECT_FUNC_AT")
#pragma pop_macro("PGR4_CALL_VIRTUAL")

namespace banjo::hand {
namespace n_S827E81A0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827E81A0::Native(ctx, base, s); } }
namespace n_S827E7C80 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827E7C80::Native(ctx, base, s); } }
namespace n_S827E7C40 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827E7C40::Native(ctx, base, s); } }
namespace n_S827ECAB8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827ECAB8::Native(ctx, base, s); } }
namespace n_S827ECB40 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827ECB40::Native(ctx, base, s); } }
namespace n_S827ED660 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827ED660::Native(ctx, base, s); } }
namespace n_S827EEDA8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827EEDA8::Native(ctx, base, s); } }
namespace n_S827E9C40 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827E9C40::Native(ctx, base, s); } }
namespace n_S827EA348 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827EA348::Native(ctx, base, s); } }
namespace n_S827E8568 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827E8568::Native(ctx, base, s); } }
namespace n_S827EC2E8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827EC2E8::Native(ctx, base, s); } }
namespace n_S827EA7A8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827EA7A8::Native(ctx, base, s); } }
namespace n_S827EB198 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827EB198::Native(ctx, base, s); } }
namespace n_S827EF240 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827EF240::Native(ctx, base, s); } }
namespace n_S827E8200 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827E8200::Native(ctx, base, s); } }
namespace n_S827F4698 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827F4698::Native(ctx, base, s); } }
namespace n_S827F46E8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827F46E8::Native(ctx, base, s); } }
namespace n_S827F4F00 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827F4F00::Native(ctx, base, s); } }
namespace n_S827FA7A0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(0u)) [[unlikely]] return false; return ::banjo::hand::n_827FA7A0::Native(ctx, base, s); } }
namespace n_S8254B660 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(3u) || !(std::is_same_v<S, ::banjo::hot::Fast> && !::banjo::hot::GuardBusy())) [[unlikely]] return false; return ::banjo::hand::n_8254B660::Native(ctx, base, s); } }
namespace n_S8254B778 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(3u) || !(std::is_same_v<S, ::banjo::hot::Fast> && !::banjo::hot::GuardBusy())) [[unlikely]] return false; return ::banjo::hand::n_8254B778::Native(ctx, base, s); } }
namespace n_S8254B888 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(3u) || !(std::is_same_v<S, ::banjo::hot::Fast> && !::banjo::hot::GuardBusy())) [[unlikely]] return false; return ::banjo::hand::n_8254B888::Native(ctx, base, s); } }
namespace n_S8254BAE0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(3u) || !(std::is_same_v<S, ::banjo::hot::Fast> && !::banjo::hot::GuardBusy())) [[unlikely]] return false; return ::banjo::hand::n_8254BAE0::Native(ctx, base, s); } }
namespace n_S82535348 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82535348::Native(ctx, base, s); } }
namespace n_S82535330 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82535330::Native(ctx, base, s); } }
namespace n_S82539188 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82539188::Native(ctx, base, s); } }
namespace n_S82538E08 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82538E08::Native(ctx, base, s); } }
namespace n_S82536F78 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82536F78::Native(ctx, base, s); } }
namespace n_S82538E88 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82538E88::Native(ctx, base, s); } }
namespace n_S828104A8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_828104A8::Native(ctx, base, s); } }
namespace n_S825391A0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825391A0::Native(ctx, base, s); } }
namespace n_S825391B0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825391B0::Native(ctx, base, s); } }
namespace n_S8253A270 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253A270::Native(ctx, base, s); } }
namespace n_S825391C0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825391C0::Native(ctx, base, s); } }
namespace n_S82540888 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82540888::Native(ctx, base, s); } }
namespace n_S8253A3D8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253A3D8::Native(ctx, base, s); } }
namespace n_S8253A488 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253A488::Native(ctx, base, s); } }
namespace n_S8253A3E8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253A3E8::Native(ctx, base, s); } }
namespace n_S8253A498 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253A498::Native(ctx, base, s); } }
namespace n_S8253AFB8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253AFB8::Native(ctx, base, s); } }
namespace n_S82530D40 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82530D40::Native(ctx, base, s); } }
namespace n_S82532C28 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82532C28::Native(ctx, base, s); } }
namespace n_S82532C50 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82532C50::Native(ctx, base, s); } }
namespace n_S82539E68 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82539E68::Native(ctx, base, s); } }
namespace n_S8252E728 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8252E728::Native(ctx, base, s); } }
namespace n_S8253ACE0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253ACE0::Native(ctx, base, s); } }
namespace n_S8253AD48 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253AD48::Native(ctx, base, s); } }
namespace n_S8253ADB0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253ADB0::Native(ctx, base, s); } }
namespace n_S8253AE18 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253AE18::Native(ctx, base, s); } }
namespace n_S8253AE80 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253AE80::Native(ctx, base, s); } }
namespace n_S8253AEE8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253AEE8::Native(ctx, base, s); } }
namespace n_S8253AF50 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253AF50::Native(ctx, base, s); } }
namespace n_S8252FE10 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8252FE10::Native(ctx, base, s); } }
namespace n_S8252FF58 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8252FF58::Native(ctx, base, s); } }
namespace n_S8252FFA8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8252FFA8::Native(ctx, base, s); } }
namespace n_S82530430 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82530430::Native(ctx, base, s); } }
namespace n_S825304E0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825304E0::Native(ctx, base, s); } }
namespace n_S82530520 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82530520::Native(ctx, base, s); } }
namespace n_S825305B0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825305B0::Native(ctx, base, s); } }
namespace n_S825305E8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825305E8::Native(ctx, base, s); } }
namespace n_S82532ED8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82532ED8::Native(ctx, base, s); } }
namespace n_S82530228 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82530228::Native(ctx, base, s); } }
namespace n_S825302D0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825302D0::Native(ctx, base, s); } }
namespace n_S825308C8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825308C8::Native(ctx, base, s); } }
namespace n_S82530078 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u) || !(std::is_same_v<S, ::banjo::hot::Fast> && !::banjo::hot::GuardBusy())) [[unlikely]] return false; return ::banjo::hand::n_82530078::Native(ctx, base, s); } }
namespace n_S823D0130 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_823D0130::Native<C>(ctx, base, s); } }
namespace n_S82532BE8 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82532BE8::Native<C>(ctx, base, s); } }
namespace n_S825391D0 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825391D0::Native<C>(ctx, base, s); } }
namespace n_S825390F0 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825390F0::Native<C>(ctx, base, s); } }
namespace n_S825407D0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825407D0::Native(ctx, base, s); } }
namespace n_S8253EB60 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253EB60::Native(ctx, base, s); } }
namespace n_S82540F68 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82540F68::Native(ctx, base, s); } }
namespace n_S82540780 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82540780::Native(ctx, base, s); } }
namespace n_S82540790 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82540790::Native(ctx, base, s); } }
namespace n_S825407A0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825407A0::Native(ctx, base, s); } }
namespace n_S825407B0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825407B0::Native(ctx, base, s); } }
namespace n_S82538800 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82538800::Native(ctx, base, s); } }
namespace n_S8252E220 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8252E220::Native(ctx, base, s); } }
namespace n_S8253DC80 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_8253DC80::Native(ctx, base, s); } }
namespace n_S825044A8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825044A8::Native(ctx, base, s); } }
namespace n_S82530D58 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82530D58::Native<C>(ctx, base, s); } }
namespace n_S82530DE0 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82530DE0::Native<C>(ctx, base, s); } }
namespace n_S82532C08 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82532C08::Native<C>(ctx, base, s); } }
namespace n_S82530CA8 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82530CA8::Native<C>(ctx, base, s); } }
namespace n_S82530CC8 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82530CC8::Native<C>(ctx, base, s); } }
namespace n_S82531070 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82531070::Native(ctx, base, s); } }
namespace n_S825310E8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825310E8::Native(ctx, base, s); } }
namespace n_S82531388 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82531388::Native(ctx, base, s); } }
namespace n_S82531A08 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82531A08::Native(ctx, base, s); } }
namespace n_S82531A18 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82531A18::Native(ctx, base, s); } }
namespace n_S82531A28 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82531A28::Native(ctx, base, s); } }
namespace n_S82837140 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82837140::Native(ctx, base, s); } }
namespace n_S82532548 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82532548::Native(ctx, base, s); } }
namespace n_S82532750 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82532750::Native(ctx, base, s); } }
namespace n_S82541A28 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82541A28::Native(ctx, base, s); } }
namespace n_S825336A8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825336A8::Native(ctx, base, s); } }
namespace n_S82533820 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82533820::Native(ctx, base, s); } }
namespace n_S825345D8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825345D8::Native(ctx, base, s); } }
namespace n_S825348C8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_825348C8::Native(ctx, base, s); } }
namespace n_S82534900 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82534900::Native(ctx, base, s); } }
namespace n_S82534838 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82534838::Native<C>(ctx, base, s); } }
namespace n_S82534880 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u)) [[unlikely]] return false; return ::banjo::hand::n_82534880::Native<C>(ctx, base, s); } }
namespace n_S825312D0 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u) || !(std::is_same_v<S, ::banjo::hot::Fast> && !::banjo::hot::GuardBusy())) [[unlikely]] return false; return ::banjo::hand::n_825312D0::Native<C>(ctx, base, s); } }
namespace n_S82541968 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(4u) || !(std::is_same_v<S, ::banjo::hot::Fast> && !::banjo::hot::GuardBusy())) [[unlikely]] return false; return ::banjo::hand::n_82541968::Native<C>(ctx, base, s); } }
namespace n_S824C9000 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(5u)) [[unlikely]] return false; return ::banjo::hand::n_824C9000::Native(ctx, base, s); } }
namespace n_S824C97F0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(5u) || !(std::is_same_v<S, ::banjo::hot::Fast> && !::banjo::hot::GuardBusy())) [[unlikely]] return false; return ::banjo::hand::n_824C97F0::Native(ctx, base, s); } }
namespace n_S824C9B80 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(5u) || !(std::is_same_v<S, ::banjo::hot::Fast> && !::banjo::hot::GuardBusy())) [[unlikely]] return false; return ::banjo::hand::n_824C9B80::Native(ctx, base, s); } }
namespace n_S824CA0A0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) { if (!SdkOn(5u)) [[unlikely]] return false; return ::banjo::hand::n_824CA0A0::Native(ctx, base, s); } }
}  // namespace banjo::hand

#else  // RENUT_KATAMARI_SDK_NATIVES off: the wrappers decline, the recompiled originals run

namespace banjo::hand {
namespace n_S827E81A0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827E7C80 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827E7C40 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827ECAB8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827ECB40 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827ED660 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827EEDA8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827E9C40 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827EA348 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827E8568 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827EC2E8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827EA7A8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827EB198 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827EF240 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827E8200 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827F4698 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827F46E8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827F4F00 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S827FA7A0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8254B660 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8254B778 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8254B888 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8254BAE0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82535348 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82535330 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82539188 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82538E08 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82536F78 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82538E88 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S828104A8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825391A0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825391B0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253A270 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825391C0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82540888 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253A3D8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253A488 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253A3E8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253A498 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253AFB8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82530D40 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82532C28 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82532C50 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82539E68 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8252E728 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253ACE0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253AD48 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253ADB0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253AE18 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253AE80 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253AEE8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253AF50 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8252FE10 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8252FF58 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8252FFA8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82530430 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825304E0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82530520 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825305B0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825305E8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82532ED8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82530228 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825302D0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825308C8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82530078 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S823D0130 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82532BE8 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825391D0 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825390F0 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825407D0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253EB60 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82540F68 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82540780 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82540790 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825407A0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825407B0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82538800 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8252E220 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S8253DC80 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825044A8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82530D58 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82530DE0 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82532C08 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82530CA8 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82530CC8 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82531070 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825310E8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82531388 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82531A08 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82531A18 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82531A28 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82837140 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82532548 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82532750 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82541A28 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825336A8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82533820 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825345D8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825348C8 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82534900 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82534838 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82534880 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S825312D0 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S82541968 { template <class C, class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S824C9000 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S824C97F0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S824C9B80 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
namespace n_S824CA0A0 { template <class S> [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; } }
}  // namespace banjo::hand

#endif
