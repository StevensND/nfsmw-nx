/**
 * @file        rex/logging/types.h
 * @brief       Log category types, constants, and configuration
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <spdlog/spdlog.h>

namespace rex {

/**
 * Lightweight handle identifying a log category.
 *
 * Internally a uint16_t index into the global category registry.
 * SDK built-in categories are registered via REXLOG_DEFINE_CATEGORY;
 * consumer categories are obtained at runtime via RegisterLogCategory().
 */
struct LogCategoryId {
  uint16_t id;
  constexpr explicit LogCategoryId(uint16_t id) : id(id) {}
  constexpr bool operator==(const LogCategoryId&) const = default;
};

/**
 * The categories whose numbers are constants (port 1492): rex::log::core() is 0, rex::log::cpu() 1 ... (macros.h). The
 * last two are the app's (renut_engine/gpu/log.h, renut_logging.h).
 */
inline constexpr const char* kBuiltInLogCategories[] = {"core", "cpu", "apu",       "gpu",        "krnl",
                                                        "sys",  "fs",  "renut_gpu", "renut_hooks"};

/**
 * Entry in the global category registry.
 * Each registered category has a human-readable name and its own spdlog logger.
 */
struct LogCategoryEntry {
  std::string name;                       /**< Category name (e.g. "core", "app.network") */
  std::shared_ptr<spdlog::logger> logger; /**< Per-category spdlog logger instance */
  std::optional<LogCategoryId> parent;
  bool has_explicit_level = false;
};

#if defined(NDEBUG)
inline constexpr auto kDefaultLogLevel = spdlog::level::info;
inline constexpr auto kVerboseLogLevel = spdlog::level::trace;
#else
inline constexpr auto kDefaultLogLevel = spdlog::level::debug;
inline constexpr auto kVerboseLogLevel = spdlog::level::trace;
#endif

/**
 * Configuration for the logging system.
 *
 * Fill out and pass to InitLogging(). All fields have sensible defaults.
 * String-keyed maps (category_levels, category_sinks) resolve by name so
 * they work for categories that haven't been registered yet.
 */
struct LogConfig {
  /** Global default log level applied to all categories unless overridden. */
  spdlog::level::level_enum default_level = spdlog::level::info;

  /** Whether to create a colored stdout sink. Intended for console-subsystem
   *  processes (CLI tools). Windowed apps should leave this false and rely on
   *  the platform debug sink created by InitLoggingEarly(). */
  bool log_to_console = false;

  /** Path to a log file, or nullptr for no file logging. */
  const char* log_file = nullptr;

  /** spdlog pattern string for the stdout console sink. */
  std::string console_pattern = "[%^%l%$] [%n] [t%t] %v";

  /** spdlog pattern string for the file sink. */
  std::string file_pattern = "[%Y-%m-%d %H:%M:%S.%e] [%l] [%n] [t%t] %v";

  /*
   * Messages at or above this level trigger an immediate flush.
   *
   * It used to be "info", that is, every log line.
   *
   * On the Switch the log lives on the SD, and a flush there is not a buffer write: it is an fwrite plus
   * an fflush that goes down to the Horizon file system, with its round trip. And it ran on the thread
   * that wrote the line. The "[native]" summary blocks are fifteen or twenty lines in a row from the
   * render thread: fifteen or twenty trips to the card within one frame. One log had seconds with 85
   * lines, and 38 of its 200 stutters fall less than 0.6 s from one of those blocks, of which there are
   * only 24 in the whole run (chance would give 23 of 200; there are 38).
   *
   * Now only warnings and errors force a flush; they are rare and they are exactly the ones worth
   * keeping if the game hangs. Normal lines accumulate in the stdio buffer and the periodic flush
   * (log_flush_interval, 1 s by default) writes them from its own thread, not from the game's. The
   * worst that can be lost in a hard hang is one second of informational lines.
   */
  spdlog::level::level_enum flush_level = spdlog::level::warn;

  /**
   * Per-category log level overrides.
   * Key is the category name (e.g. "core", "gpu", "app.network").
   * Categories not listed here use default_level.
   */
  std::map<std::string, spdlog::level::level_enum> category_levels;

  /**
   * Extra sinks added to ALL loggers alongside the default console/file sinks.
   * Useful for ring-buffer capture sinks, network sinks, etc.
   */
  std::vector<spdlog::sink_ptr> extra_sinks;

  /**
   * Per-category extra sinks. Key is category name.
   * Each vector of sinks is added ONLY to the specified category's logger.
   */
  std::map<std::string, std::vector<spdlog::sink_ptr>> category_sinks;

  /**
   * If true, per-category sinks in category_sinks REPLACE the default sinks
   * for that category rather than being added alongside them.
   * Default is false (additive).
   */
  bool category_sinks_exclusive = false;

  std::string app_name;
  std::string log_dir;
};

}  // namespace rex
