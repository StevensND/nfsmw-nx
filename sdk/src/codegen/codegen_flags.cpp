/**
 * @file        codegen/codegen_flags.cpp
 * @brief       CVar definitions for the codegen pipeline
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/cvar.h>

// clang-format off

//=============================================================================
// Codegen/Output
//=============================================================================

REXCVAR_DEFINE_UINT32(max_file_size_bytes, 1048576, "Codegen",
                      "Target source file size in bytes; sets how many recomp files a project "
                      "is split into, chosen once and then persisted")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(65536, 67108864);

REXCVAR_DEFINE_UINT32(progress_log_frequency, 100, "Codegen",
                      "Log progress every N functions")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

REXCVAR_DEFINE_UINT32(register_shard_span_bytes, 0, "Codegen",
                      "Guest address span per generated registration shard; 0 disables sharding")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(0, 0x10000000);

//=============================================================================
// Codegen/Analysis
//=============================================================================

REXCVAR_DEFINE_UINT32(max_discovery_iterations, 1000, "Codegen",
                      "Max iterations for function discovery convergence")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

REXCVAR_DEFINE_UINT32(max_vtable_iterations, 100, "Codegen",
                      "Max iterations for vtable discovery")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

REXCVAR_DEFINE_UINT32(max_resolve_iterations, 100, "Codegen",
                      "Max iterations for call target resolution")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

REXCVAR_DEFINE_UINT32(max_eh_states, 100, "Codegen",
                      "Max C++ EH states before rejecting handler")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

REXCVAR_DEFINE_UINT32(max_eh_try_blocks, 50, "Codegen",
                      "Max try blocks before rejecting handler")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

REXCVAR_DEFINE_UINT32(max_eh_ip_map_entries, 200, "Codegen",
                      "Max IP-to-state map entries")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

// Port 585 (ds2-nx 4a53af4, its function_scanner.cpp of 2026-10-31; exact).
REXCVAR_DEFINE_BOOL(codegen_jump_table_shifted_short, true, "Codegen",
                    "Port 585 (ds2-nx 4a53af4, exact): a jump table of 16-bit entries whose loaded offset is shifted "
                    "before it is added to the base (lhzx, slwi N, add) is read as 16-bit entries, each shifted by N; "
                    "before, the shift made the scanner call it a table of bytes and every case of the switch went to "
                    "the wrong handler (Dark Souls II: Scholar's event command dispatcher, the character creation "
                    "never opened). false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 670 (prototype-nx, its sdk/src/codegen/builders/system.cpp of 2026-11-28; exact).
REXCVAR_DEFINE_BOOL(codegen_dcbz_whole_line, true, "Codegen",
                    "Port 670 (prototype-nx, xenia-canary 72ce130; exact): a plain dcbz clears the whole 128-byte line "
                    "the Xbox 360 has (the address masked to 128, 128 bytes cleared), as dcbz128 does; before, 32 bytes "
                    "aligned to 32, which left 96 bytes of old data in each line a game zeroes (a port's player, NPCs and "
                    "vehicles fell through the ground). false: 32 bytes, as before. A code generation made before needs "
                    "tools/dcbz128.py (or a new generation)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_UINT32(max_seh_scope_entries, 100, "Codegen",
                      "Max SEH scope table entries")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

//=============================================================================
// Codegen/Discovery
//=============================================================================

REXCVAR_DEFINE_UINT32(backward_scan_limit, 64, "Codegen",
                      "Max instructions to scan backward for jump table patterns")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(1, 10000);

REXCVAR_DEFINE_UINT32(max_jump_table_entries, 512, "Codegen",
                      "Max entries per detected jump table")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(1, 100000);

REXCVAR_DEFINE_UINT32(max_blocks_per_function, 10000, "Codegen",
                      "Safety limit on blocks per function")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly)
    .range(1, 1000000);

// Port 586 (ds2-nx 4a53af4, SA2's "Switch case out of range" of 2026-10-05). On since port 768 (2026-12-14): off before, as it
// lost the limit of 25 switches in 8 of 17 games (read as up to 512 cases); with the shapes port 768 added, 5,808 of the 17
// games' 5,816 switches come out as before and the other 8 exactly as their compare says (the old walk read 1 to 15 junk
// entries past the end).
REXCVAR_DEFINE_BOOL(codegen_switch_bound_straight_line, true, "Codegen",
                    "Ports 586 (ds2-nx 4a53af4) and 768: a jump table's number of cases comes from forward value numbering "
                    "over the straight-line code before the bctr (rex/codegen/switch_bound.h): the bound belongs to the "
                    "value the index register holds there. The old walk took the first cmplwi / clrlwi naming the register "
                    "up to 64 instructions back, also one from before the register was reloaded (SA2 emitted 8 of 68 "
                    "cases: \"Switch case out of range\"), and read past a table's end where it found none. false: the old "
                    "walk")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 769 (upstream ReXGlue SDK v0.15.0, its 5f7e1d4b with thorgny, 7d8175ef and ee8bbf4f; BSD 3-Clause; exact).
REXCVAR_DEFINE_BOOL(codegen_jump_table_exact, true, "Codegen",
                    "Port 769 (upstream ReXGlue v0.15.0, exact): the jump table reader takes only a write to CTR as the "
                    "mtctr (a write to XER or VRSAVE was taken too), stops following the index register at any "
                    "instruction that writes it, and ends a table that has no compare before it at its lowest target or at "
                    "the next function. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// clang-format on
