/**
 * @file        cvar.h
 * @brief       cvar (configuration variable) system
 *
 * @section cvar_defining Defining CVars
 *
 * Define cvars in a single .cpp file using REXCVAR_DEFINE_* macros:
 * @code
 * // In flags.cpp or your module's .cpp file
 * REXCVAR_DEFINE_BOOL(my_flag, false, "Category", "Description");
 * REXCVAR_DEFINE_INT32(my_int, 42, "Category", "An integer setting");
 * REXCVAR_DEFINE_STRING(my_string, "default", "Category", "A string setting");
 * @endcode
 *
 * Available types: BOOL, INT32, INT64, UINT32, UINT64, DOUBLE, STRING, COMMAND
 *
 * @section cvar_commands Defining Commands
 *
 * No-argument command:
 * @code
 * REXCVAR_DEFINE_COMMAND(my_cmd, []() { DoThing(); }, "Category", "Description");
 * @endcode
 *
 * Argument-taking command (the console passes the text after the name):
 * @code
 * REXCVAR_DEFINE_COMMAND_ARGS(echo, [](std::string_view args) {
 *   REXLOG_INFO("{}", args);
 * }, "Console", "Echo arguments");
 * @endcode
 *
 * @section cvar_declaring Declaring CVars (for use in other files)
 *
 * @code
 * // In a header or other .cpp that needs access
 * REXCVAR_DECLARE(bool, my_flag);
 * REXCVAR_DECLARE(int32_t, my_int);
 * REXCVAR_DECLARE(std::string, my_string);
 * @endcode
 *
 * @section cvar_access Getting and Setting Values
 *
 * @code
 * // Type-safe access (preferred for known cvars)
 * bool value = REXCVAR_GET(my_flag);
 * REXCVAR_SET(my_flag, true);
 *
 * // String-based access (for dynamic/runtime lookup)
 * std::string str_val = rex::cvar::GetFlagByName("my_flag");
 * rex::cvar::SetFlagByName("my_flag", "true");
 * @endcode
 *
 * @section cvar_metadata Adding Metadata
 *
 * Chain metadata methods after the DEFINE macro:
 * @code
 * REXCVAR_DEFINE_INT32(scale, 1, "GPU", "Resolution scale")
 *     .range(1, 8)
 *     .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
 *
 * REXCVAR_DEFINE_STRING(backend, "d3d12", "GPU", "Render backend")
 *     .allowed({"d3d12", "vulkan"})
 *     .lifecycle(rex::cvar::Lifecycle::kInitOnly);
 *
 * REXCVAR_DEFINE_BOOL(debug_overlay, false, "Debug", "Show overlay")
 *     .debug_only();
 * @endcode
 *
 * @section cvar_guidelines Metadata Guidelines
 *
 * - .lifecycle(kInitOnly) - Device/backend selection that cannot change after init
 * - .lifecycle(kRequiresRestart) - Settings that need restart to take effect
 * - .lifecycle(kHotReload) - Default; can change at runtime with immediate effect
 * - .range(min, max) - Numeric bounds validation
 * - .allowed({...}) - String enum validation
 * - .debug_only() - Mark as debug-only (for filtering in release UIs)
 * - .validator(fn) - Custom validation function
 *
 * @section cvar_query Querying CVars
 *
 * @code
 * // List all cvars
 * auto all = rex::cvar::ListFlags();
 *
 * // Query by category or lifecycle
 * auto gpu_flags = rex::cvar::ListFlagsByCategory("GPU");
 * auto init_only = rex::cvar::ListFlagsByLifecycle(rex::cvar::Lifecycle::kInitOnly);
 *
 * // Get metadata for a specific cvar
 * const auto* info = rex::cvar::GetFlagInfo("my_flag");
 * if (info) {
 *     // Access info->lifecycle, info->constraints, info->description.str(), etc.
 * }
 *
 * // Check for modified values
 * auto modified = rex::cvar::ListModifiedFlags();
 * @endcode
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#pragma once

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <rex/string/numeric.h>

namespace rex::cvar {

//=============================================================================
// Initialization API
//=============================================================================

std::vector<std::string> Init(int argc, char** argv);
void LoadConfig(const std::filesystem::path& config_path);
// sa2-nx: the same from TOML text (an application's built-in defaults, applied before its config file, which then
// overrides them key by key). `origin` names it in the log.
void LoadConfigString(std::string_view toml_text, std::string_view origin);
// Port 1951: what a key starts with when the config file has no line of it: LoadConfigString's value, else the key's own default.
std::string ValueWithoutConfigFile(std::string_view name);
void ApplyEnvironment();
void FinalizeInit();
bool IsFinalized();
void SaveConfig(const std::filesystem::path& config_path);

//=============================================================================
// Flag Registry
//=============================================================================

enum class FlagType { Boolean, Int32, Int64, Uint32, Uint64, Double, String, Command };

// Lifecycle: when can this flag be modified?
enum class Lifecycle {
  kInitOnly,        // Can only be set during initialization (before FinalizeInit)
  kHotReload,       // Can be changed at runtime with immediate effect
  kRequiresRestart  // Can be changed, but only takes effect after restart
};

// Where a flag's current value came from, in ascending priority. A source
// never overwrites a value a higher-priority source already set.
enum class Source {
  kDefault,      // Compiled-in default
  kConfig,       // TOML config file
  kEnvironment,  // REX_* environment variable
  kCommandLine,  // --flag on the command line
  kRuntime       // SetFlagByName from the console, settings UI, or code
};

// Validation constraints
struct Constraints {
  std::optional<double> min;
  std::optional<double> max;
  std::vector<std::string> allowed_values;
  std::function<bool(std::string_view)> custom_validator;

  bool HasRangeConstraint() const { return min.has_value() || max.has_value(); }
  bool HasAllowedValues() const { return !allowed_values.empty(); }
};

// What a setting says of itself. Port 1922: of the program's own settings only where its packed text stands (rex/cvar_text.h); it is unpacked
// for whoever asks, not kept: str(), or a std::string made of it.
class FlagText {
 public:
  FlagText() = default;
  FlagText(std::string text) : text_(std::move(text)) {}
  FlagText(const char* text) : text_(text) {}
  static FlagText Packed(const uint8_t* packed) {
    FlagText t;
    t.packed_ = packed;
    return t;
  }
  std::string str() const;
  operator std::string() const { return str(); }
  bool empty() const { return text_.empty() && !(packed_ && *packed_); }

 private:
  std::string text_;
  const uint8_t* packed_ = nullptr;
};

struct FlagEntry {
  std::string name;
  FlagType type;
  std::string category;
  FlagText description;
  std::function<bool(std::string_view)> setter;
  std::function<std::string()> getter;
  std::function<void(std::string_view args)> command_callback;
  Lifecycle lifecycle = Lifecycle::kHotReload;
  Constraints constraints;
  std::string default_value;
  bool is_debug_only = false;
  Source source = Source::kDefault;
};

std::vector<FlagEntry>& GetRegistry();

/**
 * Returns the registered entry's index, or nullopt if the name was already
 * registered (logged at ERROR).
 */
std::optional<size_t> RegisterFlag(FlagEntry entry);

/**
 * Removes a flag from the registry. Used by `FlagRegistrar`'s destructor so
 * that DLL unload tears down the lambdas captured in each FlagEntry.
 */
void UnregisterFlag(std::string_view name);

bool SetFlagByName(std::string_view name, std::string_view value);

// Applies a value parsed off the command line. Returns false only when the
// value is rejected (unparseable, or outside the flag's constraints); a value
// skipped because a higher-priority source already won returns true.
bool SetFlagFromCommandLine(std::string_view name, std::string_view value);

std::string GetFlagByName(std::string_view name);

// Which source last wrote this flag. Returns Source::kDefault for unknown names.
Source GetFlagSource(std::string_view name);

// Invoke a registered command by name, passing the raw argument text.
// Returns false if `name` is not registered or is not a FlagType::Command.
bool InvokeCommand(std::string_view name, std::string_view args);

// Typed registry query. Cross-DLL access path that does not require linking
// the DLL where the cvar is defined. Slower than REXCVAR_GET (string parse +
// hash lookup), so prefer REXCVAR_GET when the defining DLL is already on the
// link line. Returns a value-initialized T when the cvar is missing or its
// stored string fails to parse.
template <typename T>
T Query(std::string_view name);

template <>
bool Query<bool>(std::string_view name);
template <>
int32_t Query<int32_t>(std::string_view name);
template <>
int64_t Query<int64_t>(std::string_view name);
template <>
uint32_t Query<uint32_t>(std::string_view name);
template <>
uint64_t Query<uint64_t>(std::string_view name);
template <>
double Query<double>(std::string_view name);
template <>
std::string Query<std::string>(std::string_view name);

std::vector<std::string> ListFlags();
std::vector<std::string> ListFlagsByCategory(std::string_view category);
std::vector<std::string> ListFlagsByLifecycle(Lifecycle lc);
const FlagEntry* GetFlagInfo(std::string_view name);
std::vector<std::string> GetPendingRestartFlags();
void ClearPendingRestartFlags();
void ResetToDefault(std::string_view name);
void ResetAllToDefaults();
bool HasNonDefaultValue(std::string_view name);
std::vector<std::string> ListModifiedFlags();
std::string SerializeToTOML();
std::string SerializeToTOML(std::string_view category);

/// Callback invoked when a CVAR value changes
/// @param name The CVAR name
/// @param new_value The new value as a string
using ChangeCallback = std::function<void(std::string_view name, std::string_view new_value)>;

/// Register a callback to be invoked when a specific CVAR changes
void RegisterChangeCallback(std::string_view name, ChangeCallback callback);

/// Unregister all callbacks for a specific CVAR
void UnregisterChangeCallbacks(std::string_view name);

/**
 * RAII handle for a registered flag. Destructor unregisters by name; on
 * duplicate-name registration `owned_name_` is empty so chain methods and
 * the destructor become no-ops and the original owner's entry is untouched.
 */
struct FlagRegistrar {
  std::string owned_name_;  // empty when registration was rejected

  explicit FlagRegistrar(FlagEntry e) {
    std::string name = e.name;
    if (RegisterFlag(std::move(e)).has_value()) {
      owned_name_ = std::move(name);
    }
  }

  FlagRegistrar(FlagRegistrar&& other) noexcept : owned_name_(std::move(other.owned_name_)) {
    other.owned_name_.clear();
  }

  ~FlagRegistrar() {
    if (!owned_name_.empty()) {
      UnregisterFlag(owned_name_);
    }
  }

  // Chain methods mutate the registered entry by name lookup.
  FlagRegistrar&& range(double min_val, double max_val) && {
    apply_([=](FlagEntry& entry) {
      entry.constraints.min = min_val;
      entry.constraints.max = max_val;
    });
    return std::move(*this);
  }

  FlagRegistrar&& allowed(std::initializer_list<std::string> values) && {
    std::vector<std::string> vals(values);
    apply_([vals = std::move(vals)](FlagEntry& entry) { entry.constraints.allowed_values = vals; });
    return std::move(*this);
  }

  FlagRegistrar&& lifecycle(Lifecycle lc) && {
    apply_([=](FlagEntry& entry) { entry.lifecycle = lc; });
    return std::move(*this);
  }

  FlagRegistrar&& debug_only() && {
    apply_([](FlagEntry& entry) { entry.is_debug_only = true; });
    return std::move(*this);
  }

  FlagRegistrar&& validator(std::function<bool(std::string_view)> fn) && {
    apply_([fn = std::move(fn)](FlagEntry& entry) mutable {
      entry.constraints.custom_validator = std::move(fn);
    });
    return std::move(*this);
  }

  // Non-copyable (prevent double registration)
  FlagRegistrar(const FlagRegistrar&) = delete;
  FlagRegistrar& operator=(const FlagRegistrar&) = delete;
  FlagRegistrar& operator=(FlagRegistrar&&) = delete;

 private:
  void apply_(std::function<void(FlagEntry&)> fn);
};

inline bool ParseDouble(std::string_view s, double& out) {
  if (s.empty())
    return false;
  char* end = nullptr;
  std::string str(s);
  out = std::strtod(str.c_str(), &end);
  return end != str.c_str() && *end == '\0';
}

}  // namespace rex::cvar

//=============================================================================
// CVars as constant data (port 1490, host code round, 2026-12-27)
//=============================================================================
//
// A definition used to be code: an accessor function with the value inside, four lambdas in three std::functions, a
// registrar object with its destructor, and about 470 bytes of static initialiser that built two copies of three
// strings; with the 2,400 cvars of a port that was 2.8 MB of machine code. Here a definition is a constant record in
// the section rex_cvars (nothing runs for it at the start) and the value a plain variable, read where it is used
// without a call. cvar.cpp builds the registry from the records when it is first asked for: the same entries, in the
// same order (the linker's order of the source files, then the order in the file: `order`).
// Only where the linker gives the bounds of a section and the program is one image; the other form stays elsewhere
// (a DLL's cvars leave the registry with it).
// A default must be a constant expression (constinit says so): every one is.
#ifndef REX_CVAR_TABLE
#if defined(__SWITCH__)
#define REX_CVAR_TABLE 1
#else
#define REX_CVAR_TABLE 0
#endif
#endif

#if REX_CVAR_TABLE
#include <rex/cvar_text.h>

namespace rex::cvar {

// A cvar's value. Zero cost over a plain variable; its own type so that REXCVAR_GET reads numbers and texts alike.
template <typename T>
struct Cell {
  T value;
  T& ref() { return value; }
};

// A text: made at its first use, as the function's static was (nothing at the start, no order between source files).
template <>
struct Cell<std::string> {
  const char* initial;
  std::string* made = nullptr;
  alignas(std::string) unsigned char place[sizeof(std::string)] = {};

  std::string& ref() {
    std::string* const text = __atomic_load_n(&made, __ATOMIC_ACQUIRE);
    if (text) [[likely]]
      return *text;
    return Make();
  }
  std::string& Make();  // cvar.cpp
};

// What follows a record: words, told apart by the first of each group.
union FlagWord {
  uint64_t tag;
  double number;
  const char* text;
  bool (*validator)(std::string_view);
};
enum class FlagExtra : uint64_t { kRange = 1, kAllowed = 2, kValidator = 3 };  // (kAllowed: the count from bit 8 up)

enum class FlagDefault : uint8_t { kText, kSigned, kUnsigned, kDouble };

template <size_t N>
struct FlagRecord;

struct FlagDef {
  uint32_t bytes;  // of the record with its words; never 0
  uint32_t unit;   // the source file (a hash of its name): the records of one file stand together
  uint32_t order;  // the place in it
  uint8_t type;          // FlagType
  uint8_t initial_kind;  // FlagDefault
  uint8_t lifecycle_;    // Lifecycle
  uint8_t debug_only_;
  const char* name;
  const char* category;
  const uint8_t* description;  // packed (port 1922: rex/cvar_text.h)
  union {
    void* cell;                         // Cell<T> of the type
    void (*command)(std::string_view);  // FlagType::Command
  };
  union {
    const char* text;
    int64_t s;
    uint64_t u;
    double d;
  } initial;
};
static_assert(sizeof(FlagDef) == 56 && alignof(FlagDef) == 8);

// The chain of a definition (.range, .allowed ...), as FlagRegistrar's, worked out by the compiler.
template <size_t N>
struct FlagRecord {
  FlagDef def;
  FlagWord words[N];  // (none for most: GNU's array of no elements)

  template <size_t M>
  constexpr FlagRecord<N + M> With(const FlagWord (&more)[M]) const {
    FlagRecord<N + M> r{def, {}};
    for (size_t i = 0; i < N; ++i)
      r.words[i] = words[i];
    for (size_t i = 0; i < M; ++i)
      r.words[N + i] = more[i];
    r.def.bytes = uint32_t(sizeof(r));
    return r;
  }
  constexpr FlagRecord<N + 3> range(double min_val, double max_val) const {
    return With<3>({{.tag = uint64_t(FlagExtra::kRange)}, {.number = min_val}, {.number = max_val}});
  }
  template <size_t M>
  constexpr FlagRecord<N + M + 1> allowed(const char* const (&values)[M]) const {
    FlagWord w[M + 1] = {{.tag = uint64_t(FlagExtra::kAllowed) | uint64_t(M) << 8}};
    for (size_t i = 0; i < M; ++i)
      w[i + 1] = FlagWord{.text = values[i]};
    return With<M + 1>(w);
  }
  constexpr FlagRecord<N + 2> validator(bool (*fn)(std::string_view)) const {
    return With<2>({{.tag = uint64_t(FlagExtra::kValidator)}, {.validator = fn}});
  }
  constexpr FlagRecord lifecycle(Lifecycle lc) const {
    FlagRecord r = *this;
    r.def.lifecycle_ = uint8_t(lc);
    return r;
  }
  constexpr FlagRecord debug_only() const {
    FlagRecord r = *this;
    r.def.debug_only_ = true;
    return r;
  }
};

// FNV-1a of the source file's name.
consteval uint32_t FlagUnit(const char* file) {
  uint32_t h = 2166136261u;
  for (; *file; ++file)
    h = (h ^ uint8_t(*file)) * 16777619u;
  return h;
}

// D: the default as it was written (its own type decides the text the registry holds, as std::to_string did).
template <typename D>
constexpr FlagRecord<0> MakeFlag(uint32_t unit, uint32_t order, FlagType type, const char* name, void* cell,
                                 D initial, const char* category, const uint8_t* description) {
  FlagRecord<0> r{};
  r.def.bytes = uint32_t(sizeof(r));
  r.def.unit = unit;
  r.def.order = order;
  r.def.type = uint8_t(type);
  r.def.lifecycle_ = uint8_t(Lifecycle::kHotReload);
  r.def.name = name;
  r.def.category = category;
  r.def.description = description;
  r.def.cell = cell;
  if constexpr (std::is_convertible_v<D, const char*>) {
    r.def.initial_kind = uint8_t(FlagDefault::kText);
    r.def.initial.text = initial;
  } else if constexpr (std::is_floating_point_v<D>) {
    r.def.initial_kind = uint8_t(FlagDefault::kDouble);
    r.def.initial.d = initial;
  } else if constexpr (std::is_unsigned_v<D> && sizeof(D) >= sizeof(unsigned)) {
    r.def.initial_kind = uint8_t(FlagDefault::kUnsigned);
    r.def.initial.u = initial;
  } else {
    r.def.initial_kind = uint8_t(FlagDefault::kSigned);
    r.def.initial.s = initial;
  }
  return r;
}
constexpr FlagRecord<0> MakeCommand(uint32_t unit, uint32_t order, const char* name, void (*command)(std::string_view),
                                    const char* category, const uint8_t* description) {
  FlagRecord<0> r = MakeFlag(unit, order, FlagType::Command, name, nullptr, "<command>", category, description);
  r.def.command = command;
  return r;
}

// The registry's entry of a record; the next record at or after `at` (nullptr: none before `end`).
FlagEntry EntryOf(const FlagDef& def);
const FlagDef* NextFlag(const void* at, const void* end);

}  // namespace rex::cvar
#else
inline std::string rex::cvar::FlagText::str() const { return text_; }
#endif  // REX_CVAR_TABLE

//=============================================================================
// CVar Macros
//=============================================================================

#if REX_CVAR_TABLE

// Declare a cvar (use in headers and TUs that need to read it). The accessor function of the other form is there too, for
// tables that hold its address (the linker drops the ones nobody names).
#define REXCVAR_DECLARE(type, name)                                                         \
  type& FLAGS_##name##_storage_();                                                          \
  extern __attribute__((visibility("hidden"))) ::rex::cvar::Cell<type> FLAGS_##name##_cell_

// Get a cvar value
#define REXCVAR_GET(name) (FLAGS_##name##_cell_.ref())

// Set a cvar value
#define REXCVAR_SET(name, value) (FLAGS_##name##_cell_.ref() = (value))

#else

// Declare a cvar (use in headers and TUs that need to read it).
// The accessor function returns a reference to the cvar's storage. Storage
// lives as a static-local inside whichever DLL contains the matching
// REXCVAR_DEFINE_*. Cross-DLL access goes through the import lib.
#define REXCVAR_DECLARE(type, name) type& FLAGS_##name##_storage_()

// Get a cvar value
#define REXCVAR_GET(name) (FLAGS_##name##_storage_())

// Set a cvar value
#define REXCVAR_SET(name, value) (FLAGS_##name##_storage_() = (value))

#endif  // REX_CVAR_TABLE

// Cross-module typed query that goes through the cvar registry by name.
// Use this when the defining DLL is not on the consumer's link line (e.g.,
// across one-way subsystem dependencies where adding the reverse link would
// create a cycle). Slower than REXCVAR_GET; prefer REXCVAR_GET when possible.
#define REXCVAR_QUERY(type, name) (::rex::cvar::Query<type>(#name))

#if REX_CVAR_TABLE

// (The names are pasted and quoted in the outer macros: a cvar may be called as some macro is.)
#define REXCVAR_RECORD_(record) __attribute__((section("rex_cvars"), used)) static constinit auto record
#define REXCVAR_PLACE_ ::rex::cvar::FlagUnit(__BASE_FILE__), __COUNTER__
// Port 1922: the description's bytes (`record`_text). (aligned(1): GCC gives an array of constants eight.)
#define REXCVAR_TEXT_(record, desc)                                                                                    \
  static constexpr auto record##_long = ::rex::cvar::text::Pack<::rex::cvar::text::Length(desc)>(desc);                \
  __attribute__((aligned(1))) static constexpr auto record##_text = ::rex::cvar::text::Fit<record##_long.size>(record##_long);
// Port 1698 (host code round, 2026-12-27): the numbers' cells in a section of their own, each at its type's alignment. GCC gave a cell, being a
// structure, eight bytes whatever it holds, and put it among its file's other data (.data or, being false, .bss): eight switches a line of the
// cache at most, and those that a frame reads lay on twice the lines (83 against 45 for the 116 seen beside the profiles' samples), each of them
// also keeping the file's other small data apart.
#define REXCVAR_CELL_IN_(type) section("rex_cells"), aligned(alignof(type))
#define REXCVAR_CELL_Boolean(type) REXCVAR_CELL_IN_(type)
#define REXCVAR_CELL_Int32(type) REXCVAR_CELL_IN_(type)
#define REXCVAR_CELL_Int64(type) REXCVAR_CELL_IN_(type)
#define REXCVAR_CELL_Uint32(type) REXCVAR_CELL_IN_(type)
#define REXCVAR_CELL_Uint64(type) REXCVAR_CELL_IN_(type)
#define REXCVAR_CELL_Double(type) REXCVAR_CELL_IN_(type)
#define REXCVAR_CELL_String(type) aligned(alignof(::rex::cvar::Cell<type>))
#define REXCVAR_DEFINE_AS_(type, kind, cell, storage, record, text, value, initial, category, desc)                  \
  __attribute__((visibility("hidden"), REXCVAR_CELL_##kind(type))) constinit ::rex::cvar::Cell<type> cell{value};  \
  type& storage() {                                                                                \
    return cell.ref();                                                                             \
  }                                                                                                \
  REXCVAR_TEXT_(record, desc)                                                                      \
  REXCVAR_RECORD_(record) =                                                                        \
      ::rex::cvar::MakeFlag(REXCVAR_PLACE_, ::rex::cvar::FlagType::kind, text, &cell, initial, category, record##_text.bytes)

// Define cvars (use in one .cpp file per cvar): the value and its record. The chain (.range, .lifecycle ...) follows the macro.
#define REXCVAR_DEFINE_BOOL(name, default_val, category, desc) \
  REXCVAR_DEFINE_AS_(bool, Boolean, FLAGS_##name##_cell_, FLAGS_##name##_storage_, _cvar_reg_##name, #name, static_cast<bool>(default_val), bool(default_val), category, desc)
#define REXCVAR_DEFINE_INT32(name, default_val, category, desc) \
  REXCVAR_DEFINE_AS_(int32_t, Int32, FLAGS_##name##_cell_, FLAGS_##name##_storage_, _cvar_reg_##name, #name, static_cast<int32_t>(default_val), (default_val), category, desc)
#define REXCVAR_DEFINE_INT64(name, default_val, category, desc) \
  REXCVAR_DEFINE_AS_(int64_t, Int64, FLAGS_##name##_cell_, FLAGS_##name##_storage_, _cvar_reg_##name, #name, static_cast<int64_t>(default_val), (default_val), category, desc)
#define REXCVAR_DEFINE_UINT32(name, default_val, category, desc) \
  REXCVAR_DEFINE_AS_(uint32_t, Uint32, FLAGS_##name##_cell_, FLAGS_##name##_storage_, _cvar_reg_##name, #name, static_cast<uint32_t>(default_val), (default_val), category, desc)
#define REXCVAR_DEFINE_UINT64(name, default_val, category, desc) \
  REXCVAR_DEFINE_AS_(uint64_t, Uint64, FLAGS_##name##_cell_, FLAGS_##name##_storage_, _cvar_reg_##name, #name, static_cast<uint64_t>(default_val), (default_val), category, desc)
#define REXCVAR_DEFINE_DOUBLE(name, default_val, category, desc) \
  REXCVAR_DEFINE_AS_(double, Double, FLAGS_##name##_cell_, FLAGS_##name##_storage_, _cvar_reg_##name, #name, static_cast<double>(default_val), (default_val), category, desc)
#define REXCVAR_DEFINE_STRING(name, default_val, category, desc) \
  REXCVAR_DEFINE_AS_(std::string, String, FLAGS_##name##_cell_, FLAGS_##name##_storage_, _cvar_reg_##name, #name, (default_val), static_cast<const char*>(default_val), category, desc)

#define REXCVAR_DEFINE_COMMAND(name, callback, category, desc)  \
  std::function<void()>& FLAGS_##name##_storage_() {            \
    static std::function<void()> storage = (callback);          \
    return storage;                                             \
  }                                                             \
  REXCVAR_TEXT_(_cvar_reg_##name, desc)                         \
  REXCVAR_RECORD_(_cvar_reg_##name) = ::rex::cvar::MakeCommand( \
      REXCVAR_PLACE_, #name, [](std::string_view) { FLAGS_##name##_storage_()(); }, category, _cvar_reg_##name##_text.bytes)

// Define an argument-taking command (see below).
#define REXCVAR_DEFINE_COMMAND_ARGS(name, callback, category, desc)    \
  std::function<void(std::string_view)>& FLAGS_##name##_storage_() {   \
    static std::function<void(std::string_view)> storage = (callback); \
    return storage;                                                    \
  }                                                                    \
  REXCVAR_TEXT_(_cvar_reg_##name, desc)                                \
  REXCVAR_RECORD_(_cvar_reg_##name) = ::rex::cvar::MakeCommand(        \
      REXCVAR_PLACE_, #name, [](std::string_view a) { FLAGS_##name##_storage_()(a); }, category, _cvar_reg_##name##_text.bytes)

#else

// Define cvars (use in one .cpp file per cvar)
// The FlagRegistrar registers the flag in its destructor, allowing method chaining.
#define REXCVAR_DEFINE_BOOL(name, default_val, category, desc)                                   \
  bool& FLAGS_##name##_storage_() {                                                              \
    static bool storage = (default_val);                                                         \
    return storage;                                                                              \
  }                                                                                              \
  static auto _cvar_reg_##name =                                                                 \
      ::rex::cvar::FlagRegistrar({#name,                                                         \
                                  ::rex::cvar::FlagType::Boolean,                                \
                                  category,                                                      \
                                  desc,                                                          \
                                  [](std::string_view v) {                                       \
                                    bool val = ::rex::string::from_string<bool>(v, false);       \
                                    FLAGS_##name##_storage_() = val;                             \
                                    return true;                                                 \
                                  },                                                             \
                                  []() { return FLAGS_##name##_storage_() ? "true" : "false"; }, \
                                  [](std::string_view) {},                                       \
                                  ::rex::cvar::Lifecycle::kHotReload,                            \
                                  {},                                                            \
                                  (default_val) ? "true" : "false",                              \
                                  false})

#define REXCVAR_DEFINE_INT32(name, default_val, category, desc)                               \
  int32_t& FLAGS_##name##_storage_() {                                                        \
    static int32_t storage = (default_val);                                                   \
    return storage;                                                                           \
  }                                                                                           \
  static auto _cvar_reg_##name =                                                              \
      ::rex::cvar::FlagRegistrar({#name,                                                      \
                                  ::rex::cvar::FlagType::Int32,                               \
                                  category,                                                   \
                                  desc,                                                       \
                                  [](std::string_view v) {                                    \
                                    int32_t val = 0;                                          \
                                    auto [ptr, ec] =                                          \
                                        std::from_chars(v.data(), v.data() + v.size(), val);  \
                                    if (ec != std::errc())                                    \
                                      return false;                                           \
                                    FLAGS_##name##_storage_() = val;                          \
                                    return true;                                              \
                                  },                                                          \
                                  []() { return std::to_string(FLAGS_##name##_storage_()); }, \
                                  [](std::string_view) {},                                    \
                                  ::rex::cvar::Lifecycle::kHotReload,                         \
                                  {},                                                         \
                                  std::to_string(default_val),                                \
                                  false})

#define REXCVAR_DEFINE_INT64(name, default_val, category, desc)                               \
  int64_t& FLAGS_##name##_storage_() {                                                        \
    static int64_t storage = (default_val);                                                   \
    return storage;                                                                           \
  }                                                                                           \
  static auto _cvar_reg_##name =                                                              \
      ::rex::cvar::FlagRegistrar({#name,                                                      \
                                  ::rex::cvar::FlagType::Int64,                               \
                                  category,                                                   \
                                  desc,                                                       \
                                  [](std::string_view v) {                                    \
                                    int64_t val = 0;                                          \
                                    auto [ptr, ec] =                                          \
                                        std::from_chars(v.data(), v.data() + v.size(), val);  \
                                    if (ec != std::errc())                                    \
                                      return false;                                           \
                                    FLAGS_##name##_storage_() = val;                          \
                                    return true;                                              \
                                  },                                                          \
                                  []() { return std::to_string(FLAGS_##name##_storage_()); }, \
                                  [](std::string_view) {},                                    \
                                  ::rex::cvar::Lifecycle::kHotReload,                         \
                                  {},                                                         \
                                  std::to_string(default_val),                                \
                                  false})

#define REXCVAR_DEFINE_UINT32(name, default_val, category, desc)                              \
  uint32_t& FLAGS_##name##_storage_() {                                                       \
    static uint32_t storage = (default_val);                                                  \
    return storage;                                                                           \
  }                                                                                           \
  static auto _cvar_reg_##name =                                                              \
      ::rex::cvar::FlagRegistrar({#name,                                                      \
                                  ::rex::cvar::FlagType::Uint32,                              \
                                  category,                                                   \
                                  desc,                                                       \
                                  [](std::string_view v) {                                    \
                                    uint32_t val = 0;                                         \
                                    auto [ptr, ec] =                                          \
                                        std::from_chars(v.data(), v.data() + v.size(), val);  \
                                    if (ec != std::errc())                                    \
                                      return false;                                           \
                                    FLAGS_##name##_storage_() = val;                          \
                                    return true;                                              \
                                  },                                                          \
                                  []() { return std::to_string(FLAGS_##name##_storage_()); }, \
                                  [](std::string_view) {},                                    \
                                  ::rex::cvar::Lifecycle::kHotReload,                         \
                                  {},                                                         \
                                  std::to_string(default_val),                                \
                                  false})

#define REXCVAR_DEFINE_UINT64(name, default_val, category, desc)                              \
  uint64_t& FLAGS_##name##_storage_() {                                                       \
    static uint64_t storage = (default_val);                                                  \
    return storage;                                                                           \
  }                                                                                           \
  static auto _cvar_reg_##name =                                                              \
      ::rex::cvar::FlagRegistrar({#name,                                                      \
                                  ::rex::cvar::FlagType::Uint64,                              \
                                  category,                                                   \
                                  desc,                                                       \
                                  [](std::string_view v) {                                    \
                                    uint64_t val = 0;                                         \
                                    auto [ptr, ec] =                                          \
                                        std::from_chars(v.data(), v.data() + v.size(), val);  \
                                    if (ec != std::errc())                                    \
                                      return false;                                           \
                                    FLAGS_##name##_storage_() = val;                          \
                                    return true;                                              \
                                  },                                                          \
                                  []() { return std::to_string(FLAGS_##name##_storage_()); }, \
                                  [](std::string_view) {},                                    \
                                  ::rex::cvar::Lifecycle::kHotReload,                         \
                                  {},                                                         \
                                  std::to_string(default_val),                                \
                                  false})

#define REXCVAR_DEFINE_DOUBLE(name, default_val, category, desc)                              \
  double& FLAGS_##name##_storage_() {                                                         \
    static double storage = (default_val);                                                    \
    return storage;                                                                           \
  }                                                                                           \
  static auto _cvar_reg_##name =                                                              \
      ::rex::cvar::FlagRegistrar({#name,                                                      \
                                  ::rex::cvar::FlagType::Double,                              \
                                  category,                                                   \
                                  desc,                                                       \
                                  [](std::string_view v) {                                    \
                                    double val = 0;                                           \
                                    if (!::rex::cvar::ParseDouble(v, val))                    \
                                      return false;                                           \
                                    FLAGS_##name##_storage_() = val;                          \
                                    return true;                                              \
                                  },                                                          \
                                  []() { return std::to_string(FLAGS_##name##_storage_()); }, \
                                  [](std::string_view) {},                                    \
                                  ::rex::cvar::Lifecycle::kHotReload,                         \
                                  {},                                                         \
                                  std::to_string(default_val),                                \
                                  false})

#define REXCVAR_DEFINE_STRING(name, default_val, category, desc)                \
  std::string& FLAGS_##name##_storage_() {                                      \
    static std::string storage = (default_val);                                 \
    return storage;                                                             \
  }                                                                             \
  static auto _cvar_reg_##name =                                                \
      ::rex::cvar::FlagRegistrar({#name,                                        \
                                  ::rex::cvar::FlagType::String,                \
                                  category,                                     \
                                  desc,                                         \
                                  [](std::string_view v) {                      \
                                    FLAGS_##name##_storage_() = std::string(v); \
                                    return true;                                \
                                  },                                            \
                                  []() { return FLAGS_##name##_storage_(); },   \
                                  [](std::string_view) {},                      \
                                  ::rex::cvar::Lifecycle::kHotReload,           \
                                  {},                                           \
                                  default_val,                                  \
                                  false})

#define REXCVAR_DEFINE_COMMAND(name, callback, category, desc)                           \
  std::function<void()>& FLAGS_##name##_storage_() {                                     \
    static std::function<void()> storage = (callback);                                   \
    return storage;                                                                      \
  }                                                                                      \
  static auto _cvar_reg_##name =                                                         \
      ::rex::cvar::FlagRegistrar({#name,                                                 \
                                  ::rex::cvar::FlagType::Command,                        \
                                  category,                                              \
                                  desc,                                                  \
                                  [](std::string_view) { return false; },                \
                                  []() { return "<command>"; },                          \
                                  [](std::string_view) { FLAGS_##name##_storage_()(); }, \
                                  ::rex::cvar::Lifecycle::kHotReload,                    \
                                  {},                                                    \
                                  "<command>",                                           \
                                  false})

// Define an argument-taking command. `callback` is convertible to
// std::function<void(std::string_view args)>; the console passes the text
// after the command name as `args`.
#define REXCVAR_DEFINE_COMMAND_ARGS(name, callback, category, desc)                         \
  std::function<void(std::string_view)>& FLAGS_##name##_storage_() {                        \
    static std::function<void(std::string_view)> storage = (callback);                      \
    return storage;                                                                         \
  }                                                                                         \
  static auto _cvar_reg_##name =                                                            \
      ::rex::cvar::FlagRegistrar({#name,                                                    \
                                  ::rex::cvar::FlagType::Command,                           \
                                  category,                                                 \
                                  desc,                                                     \
                                  [](std::string_view) { return false; },                   \
                                  []() { return "<command>"; },                             \
                                  [](std::string_view a) { FLAGS_##name##_storage_()(a); }, \
                                  ::rex::cvar::Lifecycle::kHotReload,                       \
                                  {},                                                       \
                                  "<command>",                                              \
                                  false})

#endif  // REX_CVAR_TABLE

namespace rex::cvar {
namespace testing {

class ScopedLifecycleOverride {
 public:
  ScopedLifecycleOverride();
  ~ScopedLifecycleOverride();

  ScopedLifecycleOverride(const ScopedLifecycleOverride&) = delete;
  ScopedLifecycleOverride& operator=(const ScopedLifecycleOverride&) = delete;
};

void ResetAllForTesting();

}  // namespace testing
}  // namespace rex::cvar
