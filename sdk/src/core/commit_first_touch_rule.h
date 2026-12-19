/**
 * @file    sdk/src/core/commit_first_touch_rule.h
 * @brief   Port 960 (renut-ultimate, 2026-12-19; Table Tennis's console finding): when HandleSwitchException's step (3)
 *          commits guest physical memory on its first touch.
 *
 * RexGmQueryProtect answers a page inside the guest window that has no committed backing as found with no access (true,
 * REX_GM_NONE: so the SDK's MMIO handler does not retry a page that does not exist forever). Step (3) ran only when the
 * query found nothing ("!has_permission"), so inside the window it never ran, and the first touch of uncommitted physical
 * memory was fatal on the console (Table Tennis, 4 s in, through the heap's 0xCD fill). It now also runs for a page the
 * query answered with no access that has no committed backing (RexGmIsCommitted), with the key on
 * (switch_commit_on_first_touch, g_rex_commit_first_touch). The step itself is unchanged: only physical-memory offsets
 * get a chunk committed; anything else falls through to the fatal report as before.
 */
#pragma once

namespace rex::switch_fault {

// has_permission: RexGmQueryProtect's answer; access_none: it said REX_GM_NONE; committed: RexGmIsCommitted(far)
constexpr bool CommitStepTakes(bool has_permission, bool access_none, bool committed, bool on) {
  return !has_permission || (on && access_none && !committed);
}

static_assert(CommitStepTakes(false, true, false, false) && CommitStepTakes(false, false, true, true));  // as before
static_assert(CommitStepTakes(true, true, false, true));    // the window's uncommitted page: the fix
static_assert(!CommitStepTakes(true, true, false, false));  // the key off: as before
static_assert(!CommitStepTakes(true, true, true, true));    // committed, no access (a watched page): not this step
static_assert(!CommitStepTakes(true, false, false, true));  // readable or writable: not this step

}  // namespace rex::switch_fault
