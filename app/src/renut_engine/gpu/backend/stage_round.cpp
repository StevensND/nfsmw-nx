// Ports 1660 to 1669 (host code round 2, 2026-12-27): see stage_round.h.
#include "renut_engine/gpu/backend/stage_round.h"

#include <cstdint>

#include <fmt/format.h>
#include <rex/cvar.h>

#include "renut_engine/gpu/banjo_renut_tuning.h"

#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif

// Port 1660.
REXCVAR_DEFINE_INT32(renut_stage_sample_list, 1, "Renut",
                     "deko3d renderer: which textures the draws sampled (what a barrier has to wait for and to drop from the texture cache) "
                     "is noted 1: on a list of image ids, which a barrier looks through, 0: in every texture's own object, as before, "
                     "2: both, each answer compared and a difference logged (a test, slower). The same barriers. In-run A/B 1160")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1661.
REXCVAR_DEFINE_BOOL(renut_stage_own_words, true, "Renut",
                    "deko3d renderer: the renderer writes the command words of a draw, of its buffers, textures and constants, of a scissor or a "
                    "viewport itself, the same ones deko3d's calls write (compared at start; the calls are used if any differs). In-run A/B 1161")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1662.
REXCVAR_DEFINE_BOOL(renut_stage_state_words, true, "Renut",
                    "deko3d renderer: a pipeline's command words are caught from deko3d when it is made and copied when it is bound (needs "
                    "renut_stage_own_words); vertex attributes and buffers that are off already are not turned off again. In-run A/B 1162")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1663.
REXCVAR_DEFINE_INT32(renut_stage_settled_draws, 1, "Renut",
                     "deko3d renderer: 1: a draw that follows another with the same pipeline, targets, descriptors and buffers is not prepared "
                     "again (one comparison finds that), 0: every draw is, as before, 2: every draw is, and a difference is logged (a test). "
                     "Needs renut_stage_own_words. In-run A/B 1163")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1995.
REXCVAR_DEFINE_INT32(renut_taa_marks_from, 1, "Renut",
                     "deko3d renderer, TAA's marks (renut_taa_marks), in a scene whose stencil is all 0 when they begin: 1: a draw of nothing that moves writes no "
                     "0 there before the first thing that moves was drawn: the same marks, 0: it does, as before. 2 to 5 only time the parts (wrong motion): "
                     "never a 0; no marks with their test on; no test; and a stencil shadow's draws made once, not twice (no shadow). In-run A/B 1325")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

// Port 1998.
REXCVAR_DEFINE_INT32(renut_taa_marks_over, 1, "Renut",
                     "deko3d renderer, TAA's marks beside the game's counts in the stencil (renut_taa_marks_shadows): a draw that writes depth while such counts may be "
                     "there, between the faces of a shadow's volume and the draw that asks for them: 1: one of nothing that moves goes once more in front, without "
                     "colours, and its pixels have their mark without a count being touched, 2: one of a thing that moves as well (no number where a count is), 0: the "
                     "scene's marks are given up and the moving things drawn once more, as before. In-run A/B 1326")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

// Port 1669.
REXCVAR_DEFINE_BOOL(renut_stage_empty_lines, true, "Renut",
                    "deko3d renderer: constants of 128 bytes and more: the cache lines of command memory that they fill whole are not read from "
                    "memory first (needs renut_stage_own_words and CPU-cached command memory). The same commands. In-run A/B 1164")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu::stage_round {

#if defined(PLUME_DEKO3D)
namespace {
bool Off(int target) { return banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == target; }
}  // namespace

void ApplyMarks() {
  plume::Deko3DOptions &o = plume::g_deko3dOptions;
  const int32_t marks_from = REXCVAR_GET(renut_taa_marks_from);  // port 1995
  o.marksFromFirst = uint8_t(Off(1325) ? 0 : marks_from < 0 || marks_from > 5 ? 1 : marks_from);
  const int32_t marks_over = REXCVAR_GET(renut_taa_marks_over);  // port 1998
  o.marksOver = uint8_t(Off(1326) ? 0 : marks_over < 0 || marks_over > 2 ? 1 : marks_over);
}

[[gnu::cold]] void Apply() {
  plume::Deko3DOptions &o = plume::g_deko3dOptions;
  static const int32_t sample_list = REXCVAR_GET(renut_stage_sample_list);
  o.sampleMarkList = uint8_t(Off(1160) ? 0 : sample_list < 0 || sample_list > 2 ? 1 : sample_list);
  static const bool own_words = REXCVAR_GET(renut_stage_own_words), state_words = REXCVAR_GET(renut_stage_state_words);
  o.ownWords = own_words && !Off(1161);
  o.stateWords = state_words && !Off(1162);
  ApplyMarks();
  static const bool empty_lines = REXCVAR_GET(renut_stage_empty_lines);
  o.emptyLines = empty_lines && !Off(1164);
  static const int32_t settled_draws = REXCVAR_GET(renut_stage_settled_draws);
  o.settledDraws = uint8_t(Off(1163) ? 0 : settled_draws < 0 || settled_draws > 2 ? 1 : settled_draws);
}

[[gnu::cold]] std::string Report() {
  const plume::Deko3DSampleMarks &marks = plume::Deko3DSampleMarksNow();  // the stage's: a figure may be a frame old
  const auto &stats = plume::GetDeko3DStats();
  return fmt::format("; textures sampled (renut_stage_sample_list {}, A/B 1160): {} handles, {} of them put on the list, {} questions of the "
                     "barriers, {} times full; pipelines bound by deko3d's calls (renut_stage_state_words, A/B 1162): {} of {}; "
                     "draws not prepared again (renut_stage_settled_draws, A/B 1163): {} of {}, {} found different",
                     marks.mode, marks.asked, marks.noted, marks.questions, marks.full, stats.pipelineBindsByCalls.load(std::memory_order_relaxed),
                     stats.pipelineBinds.load(std::memory_order_relaxed), stats.settledDraws.load(std::memory_order_relaxed),
                     stats.draws.load(std::memory_order_relaxed), stats.settledWrong.load(std::memory_order_relaxed));
}
#else
void Apply() {}
void ApplyMarks() {}
std::string Report() { return {}; }
#endif

}  // namespace renut::gpu::stage_round
