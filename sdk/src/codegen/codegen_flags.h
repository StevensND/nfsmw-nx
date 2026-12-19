/**
 * @file        codegen/codegen_flags.h
 * @brief       CVar declarations for the codegen pipeline
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cstdint>
#include <string>

#include <rex/cvar.h>

// Codegen/Output
REXCVAR_DECLARE(uint32_t, max_file_size_bytes);
REXCVAR_DECLARE(uint32_t, progress_log_frequency);
REXCVAR_DECLARE(uint32_t, register_shard_span_bytes);

// Codegen/Analysis
REXCVAR_DECLARE(uint32_t, max_discovery_iterations);
REXCVAR_DECLARE(uint32_t, max_vtable_iterations);
REXCVAR_DECLARE(uint32_t, max_resolve_iterations);
REXCVAR_DECLARE(uint32_t, max_eh_states);
REXCVAR_DECLARE(uint32_t, max_eh_try_blocks);
REXCVAR_DECLARE(uint32_t, max_eh_ip_map_entries);
REXCVAR_DECLARE(uint32_t, max_seh_scope_entries);
REXCVAR_DECLARE(bool, codegen_jump_table_shifted_short);  // port 585
REXCVAR_DECLARE(bool, codegen_dcbz_whole_line);  // port 670

// Codegen/Discovery
REXCVAR_DECLARE(uint32_t, backward_scan_limit);
REXCVAR_DECLARE(uint32_t, max_jump_table_entries);
REXCVAR_DECLARE(uint32_t, max_blocks_per_function);

// Port 586
REXCVAR_DECLARE(bool, codegen_switch_bound_straight_line);
REXCVAR_DECLARE(bool, codegen_jump_table_exact);  // port 769
