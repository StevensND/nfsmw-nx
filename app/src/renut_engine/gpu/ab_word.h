// Port 2027 (juiced2-nx, EN07Z, 2026-12-28): the in-run A/B's words (banjo_renut_tuning.cpp: the target in its off half), for the files
// that do not take banjo_renut_tuning.h. Six of them declared the words for themselves without a look at SSASR_NO_AB, the option of a
// release build in which they are constants (ssasr_no_ab.h): that build did not compile. tools/tests/no_ab_words_test.py finds the next.
#pragma once
#if defined(SSASR_NO_AB)
#include "renut_engine/gpu/ssasr_no_ab.h"
#else
#include <atomic>
namespace banjo::renut_gpu {
extern std::atomic<int> g_ab_off;
extern int g_ab_off_plain;
}  // namespace banjo::renut_gpu
#endif
