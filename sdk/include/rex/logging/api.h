/**
 * @file        rex/logging/api.h
 * @brief       Logging system function declarations and CVAR declarations
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <rex/logging/types.h>

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

#include <rex/cvar.h>

// Logging CVAR declarations (defined in logging.cpp)
REXCVAR_DECLARE(std::string, log_level);
REXCVAR_DECLARE(std::string, log_file);
REXCVAR_DECLARE(bool, log_verbose);
REXCVAR_DECLARE(bool, log_noisy);
REXCVAR_DECLARE(int32_t, log_flush_interval);
REXCVAR_DECLARE(int32_t, log_max_file_size_mb);
REXCVAR_DECLARE(int32_t, log_max_files);

namespace rex {

/* =========================================================================
   Log Level Guidelines
   =========================================================================
   TRACE    - Per-instruction, per-iteration detail (massive output)
   DEBUG    - Development info, function entry/exit, intermediate state
   INFO     - Normal operational events, progress updates
   WARN     - Recoverable issues, fallback behaviors, unsupported features
   ERROR    - Serious problems affecting functionality
   CRITICAL - Fatal errors, memory corruption, unrecoverable state
   ========================================================================= */

/**
 * Initialize the logging system with full configuration.
 *
 * Creates shared sinks and loggers for all built-in categories.
 * Safe to call multiple times; subsequent calls update levels only.
 *
 * @param config  Logging configuration.
 */
void InitLogging(const LogConfig& config);

/**
 * Initialize logging with simple parameters (convenience overload).
 *
 * @param log_file  Path to log file, or nullptr for no file logging.
 * @param level     Default log level for all categories.
 */
void InitLogging(const char* log_file = nullptr,
                 spdlog::level::level_enum level = spdlog::level::info);

/**
 * Early-phase logging initialization (before config is loaded).
 * Creates a platform debug sink (OutputDebugString on Windows, stdout elsewhere)
 * so log lines emitted before InitLogging() is called are captured.
 */
void InitLoggingEarly();

/**
 * Flush all loggers and shut down the logging system.
 */
void ShutdownLogging();

/**
 * Flush all loggers without tearing down the logging system.
 *
 * Use before a hard process exit (std::_Exit) when other threads may still be
 * logging: unlike ShutdownLogging it leaves the registry and sinks intact, so a
 * concurrent logger cannot hit freed state.
 */
void FlushLogging();

/**
 * Register a new log category at runtime.
 *
 * The returned handle can be used with REXLOG_CAT_* macros and all
 * category-accepting API functions. The category's logger is created
 * with the current default sinks and any matching entries from the
 * stored LogConfig::category_levels and LogConfig::category_sinks.
 *
 * Thread-safe but intended to be called during startup.
 *
 * @param name  Human-readable category name (e.g. "app.network").
 * @return      Handle for the new category.
 */
LogCategoryId RegisterLogCategory(const char* name);

LogCategoryId RegisterLogSubcategory(const char* name, LogCategoryId parent);
void SetRootLevel(LogCategoryId root, spdlog::level::level_enum level);

/**
 * Look up a category by name.
 *
 * @param name  Category name to search for (case-sensitive).
 * @return      Category handle, or std::nullopt if not found.
 */
std::optional<LogCategoryId> FindCategory(const std::string& name);

/**
 * Get a read-only view of all registered categories.
 *
 * @return  Span over the registry entries in registration order.
 */
std::span<const LogCategoryEntry> GetAllCategories();

/**
 * Get the raw logger pointer for a category (zero overhead).
 *
 * This is the fast path used by logging macros. Returns nullptr if
 * the category is not yet initialized.
 *
 * @param category  Category handle.
 * @return          Raw pointer to the spdlog logger (not owning).
 */
spdlog::logger* GetLoggerRaw(LogCategoryId category);

/* =========================================================================
   A log statement's test and its call (port 1492, host code round, 2026-12-27; the macros of macros.h)
   =========================================================================
   A statement was, where it stands: the category's first-use static, a call for the logger, its null and level tests,
   the source location built on the stack, and a call into a template of about 800 bytes for each list of argument types.
   Thousands of them stand in a port, many in functions that run every frame.

   Now: one byte a category holds the lowest level its logger writes (LogWanted: a load and a compare; nothing is called,
   so no register is given up for it), and the rest is out of line: LogOut takes the arguments, small ones by value, and
   only lists them; LogWrite (logging.cpp) does the work once for the whole program. What spdlog's own templates did
   there still stands there: the level asked again, the text, the sinks, its catch of a formatter's exception.

   logging.cpp keeps the byte at every place that makes a logger or sets a level (SetCategoryLevel, SetAllLevels,
   SetRootLevel, InitLogging). A level set on the spdlog logger itself is not seen by the statements.
   ========================================================================= */
#ifndef REX_LOG_OUT_OF_LINE
#if defined(__SWITCH__)
#define REX_LOG_OUT_OF_LINE 1
#else
#define REX_LOG_OUT_OF_LINE 0  // (the bytes would have to cross a DLL's border)
#endif
#endif

#if REX_LOG_OUT_OF_LINE
/** Categories with a byte; a later one always asks its logger. */
inline constexpr size_t kLogGates = 32;
/** The lowest level each category's logger writes: 0 while there is no logger yet (LogWrite makes them). */
extern __attribute__((visibility("hidden"))) uint8_t g_log_gate[kLogGates];

inline bool LogWanted(LogCategoryId category, spdlog::level::level_enum level) {
  // (one byte, volatile: the plain load a relaxed atomic one is, which GCC gives an instruction more for its address)
  return category.id >= kLogGates || unsigned(level) >= *static_cast<const volatile uint8_t*>(&g_log_gate[category.id]);
}

/** What a statement knows of itself: constant data, two instructions to name (its text and its arguments do not fit). */
struct LogSite {
  const char* file;
  const char* function;
  uint32_t line;
  spdlog::level::level_enum level;
};

[[gnu::cold]] void LogWrite(const LogSite& site, LogCategoryId category, fmt::string_view format,
                            fmt::format_args args) noexcept;
[[gnu::cold]] void LogText(const LogSite& site, LogCategoryId category, fmt::string_view text) noexcept;

namespace detail {
template <typename T>
inline constexpr bool kLogByValue = std::is_trivially_copy_constructible_v<T> && std::is_trivially_destructible_v<T> &&
                                    !std::is_array_v<T> && !std::is_function_v<T> && !std::is_abstract_v<T> &&
                                    sizeof(T) <= 16;
template <typename T, typename... U>
inline constexpr bool kLogOneOf = (std::is_same_v<T, U> || ...);
template <typename T>  // (not bool or a character: fmt writes those another way)
inline constexpr bool kLogNumber = kLogOneOf<T, signed char, unsigned char, short, unsigned short, int, unsigned,
                                             long, unsigned long, long long, unsigned long long>;

/** What LogOut takes for an argument A: what fmt itself makes of it where that is a value (one LogOut for many lists). */
template <typename A>
struct LogPass {
  using T = std::remove_cvref_t<A>;
  static auto Of() {
    if constexpr (kLogNumber<T>) {  // the four integers fmt knows
      if constexpr (sizeof(T) < 8)
        return std::type_identity<std::conditional_t<std::is_signed_v<T>, int, unsigned>>{};
      else
        return std::type_identity<std::conditional_t<std::is_signed_v<T>, long long, unsigned long long>>{};
    } else if constexpr (std::is_same_v<std::decay_t<T>, char*> || std::is_same_v<std::decay_t<T>, const char*>) {
      return std::type_identity<const char*>{};  // (an array of char too: fmt reads it to its 0)
    } else if constexpr (std::is_same_v<T, std::string>) {
      return std::type_identity<std::string_view>{};
    } else if constexpr (kLogByValue<T>) {
      return std::type_identity<T>{};
    } else {
      return std::type_identity<std::remove_reference_t<A>&>{};
    }
  }
  using type = typename decltype(Of())::type;
};

template <typename... P>
[[gnu::cold, gnu::noinline]] void LogOut(const LogSite& site, LogCategoryId category, const char* format,
                                         size_t format_size, P... args) noexcept {
  LogWrite(site, category, fmt::string_view(format, format_size), fmt::make_format_args(args...));
}
}  // namespace detail

/** The overloads of spdlog::logger::log: a format string with its arguments, a text as it is, any other value. */
template <typename... A>
[[gnu::always_inline]] inline void LogAt(const LogSite& site, LogCategoryId category,
                                          fmt::format_string<A...> format, A&&... args) {
  const fmt::string_view text = format;
  detail::LogOut<typename detail::LogPass<A>::type...>(site, category, text.data(), text.size(), args...);
}
[[gnu::always_inline]] inline void LogAt(const LogSite& site, LogCategoryId category, fmt::string_view text) {
  LogText(site, category, text);
}
template <typename T>
  requires(!spdlog::is_convertible_to_any_format_string<const T&>::value)
[[gnu::always_inline]] inline void LogAt(const LogSite& site, LogCategoryId category, const T& value) {
  LogAt(site, category, "{}", value);
}
#endif  // REX_LOG_OUT_OF_LINE

/**
 * Get the shared logger pointer for a category.
 *
 * Prefer GetLoggerRaw() in hot paths. This overload is useful when
 * you need to hold the logger or manipulate its sinks.
 *
 * @param category  Category handle.
 * @return          Shared pointer to the spdlog logger.
 */
std::shared_ptr<spdlog::logger> GetLogger(LogCategoryId category);

/**
 * Get the default (Core) logger.
 *
 * @return  Shared pointer to the Core category logger.
 */
std::shared_ptr<spdlog::logger> GetLogger();

/**
 * Set the log level for a specific category at runtime.
 *
 * @param category  Category handle.
 * @param level     New log level.
 */
void SetCategoryLevel(LogCategoryId category, spdlog::level::level_enum level);

/**
 * Set the log level for all registered categories.
 *
 * @param level  New log level.
 */
void SetAllLevels(spdlog::level::level_enum level);

/**
 * Register a CVAR change callback for the "log_level" CVAR.
 * Call this after InitLogging() to enable runtime level changes.
 */
void RegisterLogLevelCallback();

/**
 * Add a sink to all current and future loggers.
 *
 * @param sink  Shared pointer to the spdlog sink.
 */
void AddSink(spdlog::sink_ptr sink);

/**
 * Add a sink to a specific category's logger only.
 *
 * @param category  Category handle.
 * @param sink      Shared pointer to the spdlog sink.
 */
void AddSink(LogCategoryId category, spdlog::sink_ptr sink);

/**
 * Remove a sink from all loggers.
 *
 * @param sink  The sink to remove (matched by pointer identity).
 */
void RemoveSink(spdlog::sink_ptr sink);

/**
 * Remove a sink from a specific category's logger.
 *
 * @param category  Category handle.
 * @param sink      The sink to remove (matched by pointer identity).
 */
void RemoveSink(LogCategoryId category, spdlog::sink_ptr sink);

/**
 * Replace the global console sink on every registered logger with `sink`.
 * Pass nullptr to remove the console sink without replacement.
 *
 * @param sink  New console sink, or nullptr to remove.
 */
void ReplaceConsoleSink(spdlog::sink_ptr sink);

/**
 * Update the format pattern on the stdout console sink.
 *
 * @param pattern  spdlog pattern string.
 */
void SetConsolePattern(const std::string& pattern);

/**
 * Update the format pattern on the file sink.
 *
 * @param pattern  spdlog pattern string.
 */
void SetFilePattern(const std::string& pattern);

/**
 * Parse a log level string to spdlog level enum.
 *
 * Accepts: "trace", "debug", "info", "warn"/"warning", "error"/"err",
 * "critical", "off". Case-insensitive.
 *
 * @param level_str  Level name string.
 * @return           Parsed level, or std::nullopt if invalid.
 */
std::optional<spdlog::level::level_enum> ParseLogLevel(const std::string& level_str);

/**
 * Parse log level from string, returning a default on failure.
 *
 * @param level_str      Level name string.
 * @param default_level  Fallback level if parsing fails.
 * @return               Parsed level or default_level.
 */
spdlog::level::level_enum ParseLogLevelOr(const std::string& level_str,
                                          spdlog::level::level_enum default_level);

/**
 * Build a LogConfig from CLI arguments and environment variables.
 *
 * Precedence: CLI args > environment (REX_LOG_LEVEL) > build-type default.
 *
 * @param log_file         Path to log file, or nullptr.
 * @param cli_level        Global level from CLI (empty string = not set).
 * @param category_levels  Per-category level overrides from CLI.
 * @return                 Populated LogConfig.
 */
LogConfig BuildLogConfig(const char* log_file, const std::string& cli_level,
                         const std::map<std::string, std::string>& category_levels);

std::map<std::string, std::string> ParseCategoryLevelsFromConfig(
    const std::filesystem::path& config_path);

}  // namespace rex
