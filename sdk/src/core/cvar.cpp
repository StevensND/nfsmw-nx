/**
 * @file        cvar.cpp
 * @brief       Configuration variable system implementation
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#include <cstdio>  // port 193
#include <algorithm>
#include <bit>
#include <atomic>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(__SWITCH__)
#include "cvar_args.h"  // port 1498: the command line without CLI11
#else
#include <CLI/CLI.hpp>
#endif

#include <rex/cold_sort.h>  // port 1499
#include <rex/cvar.h>
#include <rex/filesystem/no_throw.h>  // port 2071
#include <rex/logging.h>
#include <rex/platform/env.h>

#include "cvar_table.h"

#include <toml++/toml.hpp>

namespace rex::cvar {

namespace {

bool g_finalized = false;
bool g_lifecycle_override = false;
std::mutex g_mutex;

// Set once cvar::Init has parsed the command line; later registrations are
// from runtime-loaded modules and drain pending values.
std::atomic<bool> g_init_done = false;

// Recursive: FlagRegistrar chain methods re-enter; change callbacks invoked
// from SetFlagByName must not mutate the registry.
std::recursive_mutex& GetRegistryMutex() {
  static std::recursive_mutex m;
  return m;
}

// Flag registry - use functions to avoid static init order issues
#if REX_CVAR_TABLE
// Port 1490: filled from the records of the program (rex/cvar.h) when it is first asked for. The linker keeps every record,
// because the section's bounds are named here.
extern "C" {
extern const char __start_rex_cvars[] __attribute__((weak, visibility("hidden")));
extern const char __stop_rex_cvars[] __attribute__((weak, visibility("hidden")));
}

struct Registry {
  std::vector<FlagEntry> storage;
  std::unordered_map<std::string, size_t> index;
  std::vector<std::string> twice;  // names of a second definition, not yet reported

  Registry() {
    // The order of the definitions: the source files as the linker has them, in each the order in the file (which the
    // compiler does not promise for the records themselves).
    std::vector<std::pair<uint64_t, const FlagDef*>> records;
    std::unordered_map<uint32_t, uint32_t> files;
    for (const FlagDef* d = NextFlag(__start_rex_cvars, __stop_rex_cvars); d;
         d = NextFlag(reinterpret_cast<const char*>(d) + d->bytes, __stop_rex_cvars)) {
      const uint32_t file = files.try_emplace(d->unit, uint32_t(files.size())).first->second;
      records.emplace_back(uint64_t(file) << 32 | d->order, d);
    }
    rex::ColdSort(records.begin(), records.end());
    // (The room a vector grown one by one had: a key registered later, a key binding, moved no entry before and moves none now.)
    storage.reserve(std::bit_ceil(records.size() + 1));
    index.reserve(records.size());
    for (const auto& [place, d] : records) {
      if (index.try_emplace(d->name, storage.size()).second) {
        storage.push_back(EntryOf(*d));
      } else {
        twice.emplace_back(d->name);
      }
    }
  }
};

Registry& GetRegistryData() {
  static Registry registry;
  if (!registry.twice.empty()) [[unlikely]] {
    for (const std::string& name : std::exchange(registry.twice, {})) {
      REXLOG_ERROR("cvar: duplicate registration of '{}'; second registration ignored", name);
    }
  }
  return registry;
}

std::vector<FlagEntry>& GetRegistryStorage() {
  return GetRegistryData().storage;
}

std::unordered_map<std::string, size_t>& GetRegistryIndex() {
  return GetRegistryData().index;
}
#else
std::vector<FlagEntry>& GetRegistryStorage() {
  static std::vector<FlagEntry> registry;
  return registry;
}

std::unordered_map<std::string, size_t>& GetRegistryIndex() {
  static std::unordered_map<std::string, size_t> index;
  return index;
}
#endif

// Serialize a string cvar value as a TOML value. Let toml++ choose the
// representation and do the escaping for us (it uses a literal '...' string
// for values like Windows paths, e.g. 'X:\\Game', and a basic "..." string
// otherwise). Writing the value raw instead would produce invalid TOML that
// toml++ rejects on the next LoadConfig, silently discarding the whole file
// and reverting the game to stock defaults.
std::string FormatTomlString(std::string_view value) {
  std::ostringstream oss;
  toml::value v = toml::value<std::string>(std::string(value));
  oss << v;
  return oss.str();
}

// Format a parsed TOML scalar node back into its TOML literal form so an
// existing config key that the cvar registry does not own can be written back
// verbatim when saving. Returns an empty string for unsupported types.
std::string FormatTomlNode(const toml::node& value) {
  if (value.is_boolean()) {
    return value.as_boolean()->get() ? "true" : "false";
  }
  if (value.is_integer()) {
    return std::to_string(value.as_integer()->get());
  }
  if (value.is_floating_point()) {
    return std::to_string(value.as_floating_point()->get());
  }
  if (value.is_string()) {
    return FormatTomlString(value.as_string()->get());
  }
  return std::string();
}

// Values that arrived before their cvar was registered; runtime-loaded
// modules register cvars long after Init/LoadConfig.
struct PendingValues {
  std::optional<std::string> cmdline;
  std::optional<std::string> config;
};

std::unordered_map<std::string, PendingValues>& GetPendingValuesStorage() {
  static std::unordered_map<std::string, PendingValues> pending;
  return pending;
}

// Convert flag name to environment variable: gpu_vsync -> REX_GPU_VSYNC
std::string FlagNameToEnvVar(std::string_view name) {
  std::string result = "REX_";
  for (char c : name) {
    result += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return result;
}

enum class ApplyResult { kApplied, kSkipped, kRejected };

ApplyResult SetFlagFromSource(std::string_view name, std::string_view value, Source source);

bool Outranks(Source source, const FlagEntry& entry) {
  return source >= entry.source;
}

// Unvalidated apply, for the command line and environment paths.
bool ApplyFromSource(FlagEntry& entry, std::string_view value, Source source) {
  if (!Outranks(source, entry) || !entry.setter(value)) {
    return false;
  }
  entry.source = source;
  return true;
}

// Port 1951: the application's built-in values by key (ValueWithoutConfigFile).
std::vector<std::pair<std::string, std::string>>& GetBuiltInStorage() {
  static std::vector<std::pair<std::string, std::string>> values;
  return values;
}
[[gnu::cold, gnu::noinline]] void NoteBuiltIn(const std::string& key, const std::string& value) { GetBuiltInStorage().emplace_back(key, value); }

// Recursively apply TOML values
void ApplyTomlTable(const toml::table& table, const std::string& prefix, bool built_in = false) {
  for (const auto& [key, value] : table) {
    std::string full_key = prefix.empty() ? std::string(key) : prefix + "_" + std::string(key);

    if (value.is_table()) {
      ApplyTomlTable(*value.as_table(), full_key, built_in);
    } else {
      std::string value_str;
      if (value.is_boolean()) {
        value_str = value.as_boolean()->get() ? "true" : "false";
      } else if (value.is_integer()) {
        value_str = std::to_string(value.as_integer()->get());
      } else if (value.is_floating_point()) {
        value_str = std::to_string(value.as_floating_point()->get());
      } else if (value.is_string()) {
        value_str = value.as_string()->get();
      } else {
        REXLOG_WARN("Config: unsupported type for key '{}'", full_key);
        continue;
      }
      if (built_in) NoteBuiltIn(full_key, value_str);

      if (GetFlagInfo(full_key) == nullptr) {
        std::lock_guard lock(GetRegistryMutex());
        GetPendingValuesStorage()[full_key].config = value_str;
        REXLOG_DEBUG("Config: '{}' deferred (cvar not yet registered)", full_key);
        continue;
      }

      switch (SetFlagFromSource(full_key, value_str, Source::kConfig)) {
        case ApplyResult::kApplied:
          REXLOG_DEBUG("Config: {} = {}", full_key, value_str);
          break;
        case ApplyResult::kSkipped:
          REXLOG_DEBUG("Config: {} ignored, already set by a higher-priority source", full_key);
          break;
        case ApplyResult::kRejected:
          REXLOG_WARN("Config: invalid value for cvar '{}'", full_key);
          break;
      }
    }
  }
}

// todo(tomc): move restart manager to Runtime
std::vector<std::string>& GetPendingRestartStorage() {
  static std::vector<std::string> pending;
  return pending;
}

// Callback storage for change notifications
std::unordered_map<std::string, std::vector<ChangeCallback>>& GetCallbackStorage() {
  static std::unordered_map<std::string, std::vector<ChangeCallback>> callbacks;
  return callbacks;
}

void MarkPendingRestart(std::string_view name) {
  auto& pending = GetPendingRestartStorage();
  std::string name_str(name);
  if (std::find(pending.begin(), pending.end(), name_str) == pending.end()) {
    pending.push_back(name_str);
  }
}

bool ValidateConstraints(const FlagEntry& entry, std::string_view value) {
  const auto& c = entry.constraints;

  // Range validation for numeric types
  if (c.HasRangeConstraint()) {
    double numeric_val = 0;
    if (entry.type == FlagType::String || entry.type == FlagType::Boolean) {
      // These types don't have numeric range constraints
    } else if (entry.type == FlagType::Double) {
      if (!ParseDouble(value, numeric_val))
        return false;
    } else {
      // Integer types
      int64_t int_val = 0;
      auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), int_val);
      if (ec != std::errc())
        return false;
      numeric_val = static_cast<double>(int_val);
    }

    if (c.min.has_value() && numeric_val < *c.min) {
      REXLOG_WARN("Flag '{}': value {} below min ({})", entry.name, value, *c.min);
      return false;
    }
    if (c.max.has_value() && numeric_val > *c.max) {
      REXLOG_WARN("Flag '{}': value {} exceeds max ({})", entry.name, value, *c.max);
      return false;
    }
  }

  // Allowed values validation
  if (c.HasAllowedValues()) {
    bool found = false;
    for (const auto& allowed : c.allowed_values) {
      if (allowed == value) {
        found = true;
        break;
      }
    }
    if (!found) {
      REXLOG_WARN("Flag '{}': '{}' not in allowed values", entry.name, value);
      return false;
    }
  }

  // Custom validator
  if (c.custom_validator && !c.custom_validator(value)) {
    REXLOG_WARN("Flag '{}': custom validation failed for '{}'", entry.name, value);
    return false;
  }

  return true;
}

}  // namespace

//=============================================================================
// Registry
//=============================================================================

std::vector<FlagEntry>& GetRegistry() {
  return GetRegistryStorage();
}

std::optional<size_t> RegisterFlag(FlagEntry entry) {
  std::lock_guard lock(GetRegistryMutex());
  (void)GetCallbackStorage();
  (void)GetPendingRestartStorage();
  auto& index = GetRegistryIndex();
  auto& storage = GetRegistryStorage();
  auto it = index.find(entry.name);
  if (it != index.end()) {
    REXLOG_ERROR("cvar: duplicate registration of '{}'; second registration ignored", entry.name);
    return std::nullopt;
  }
  size_t pos = storage.size();
  index[entry.name] = pos;
  storage.push_back(std::move(entry));

  // Late registration: replay pending values in ascending priority.
  if (g_init_done) {
    FlagEntry& stored = storage[pos];
    auto& pending = GetPendingValuesStorage();
    auto pending_it = pending.find(stored.name);
    if (pending_it != pending.end() && pending_it->second.config) {
      ApplyFromSource(stored, *pending_it->second.config, Source::kConfig);
    }
    auto env_value = rex::platform::env::get(FlagNameToEnvVar(stored.name));
    if (env_value.has_value()) {
      ApplyFromSource(stored, *env_value, Source::kEnvironment);
    }
    if (pending_it != pending.end()) {
      if (pending_it->second.cmdline) {
        ApplyFromSource(stored, *pending_it->second.cmdline, Source::kCommandLine);
      }
      pending.erase(pending_it);
    }
  }
  return pos;
}

void UnregisterFlag(std::string_view name) {
  std::lock_guard lock(GetRegistryMutex());
  auto& index = GetRegistryIndex();
  auto& storage = GetRegistryStorage();
  std::string key(name);
  auto idx_it = index.find(key);
  if (idx_it == index.end()) {
    return;
  }
  size_t pos = idx_it->second;
  index.erase(idx_it);
  storage.erase(storage.begin() + pos);
  for (auto& [n, i] : index) {
    if (i > pos) {
      --i;
    }
  }
  GetCallbackStorage().erase(key);
  auto& pending = GetPendingRestartStorage();
  pending.erase(std::remove(pending.begin(), pending.end(), key), pending.end());
}

void FlagRegistrar::apply_(std::function<void(FlagEntry&)> fn) {
  if (owned_name_.empty()) {
    return;
  }
  std::lock_guard lock(GetRegistryMutex());
  auto& index = GetRegistryIndex();
  auto it = index.find(owned_name_);
  if (it == index.end()) {
    return;
  }
  fn(GetRegistryStorage()[it->second]);
}

namespace {

ApplyResult SetFlagFromSource(std::string_view name, std::string_view value, Source source) {
  std::lock_guard lock(GetRegistryMutex());
  auto it = GetRegistryIndex().find(std::string(name));
  if (it == GetRegistryIndex().end()) {
    return ApplyResult::kRejected;
  }

  auto& entry = GetRegistryStorage()[it->second];

  if (!Outranks(source, entry)) {
    return ApplyResult::kSkipped;
  }

  if (!g_lifecycle_override && entry.lifecycle == Lifecycle::kInitOnly && IsFinalized()) {
    REXLOG_WARN("Cannot modify init-only flag '{}' after initialization", name);
    return ApplyResult::kRejected;
  }

  if (!ValidateConstraints(entry, value)) {
    return ApplyResult::kRejected;
  }

  if (!entry.setter(value)) {
    return ApplyResult::kRejected;
  }
  entry.source = source;

  if (entry.lifecycle == Lifecycle::kRequiresRestart) {
    MarkPendingRestart(name);
  }

  auto& callbacks = GetCallbackStorage();
  auto callback_it = callbacks.find(std::string(name));
  if (callback_it != callbacks.end()) {
    for (const auto& callback : callback_it->second) {
      callback(name, value);
    }
  }

  return ApplyResult::kApplied;
}

}  // namespace

bool SetFlagByName(std::string_view name, std::string_view value) {
  return SetFlagFromSource(name, value, Source::kRuntime) == ApplyResult::kApplied;
}

bool SetFlagFromCommandLine(std::string_view name, std::string_view value) {
  return SetFlagFromSource(name, value, Source::kCommandLine) != ApplyResult::kRejected;
}

bool InvokeCommand(std::string_view name, std::string_view args) {
  std::function<void(std::string_view)> cb;
  {
    std::lock_guard lock(GetRegistryMutex());
    auto it = GetRegistryIndex().find(std::string(name));
    if (it == GetRegistryIndex().end()) {
      return false;
    }
    const auto& entry = GetRegistryStorage()[it->second];
    if (entry.type != FlagType::Command) {
      return false;
    }
    // Copy the callback out from under the lock; GetFlagInfo pointers are
    // invalidated by registry mutation and a command may touch the registry.
    cb = entry.command_callback;
  }
  if (!cb) {
    return false;
  }
  cb(args);
  return true;
}

std::string GetFlagByName(std::string_view name) {
  std::lock_guard lock(GetRegistryMutex());
  auto it = GetRegistryIndex().find(std::string(name));
  if (it == GetRegistryIndex().end()) {
    return "";
  }

  return GetRegistryStorage()[it->second].getter();
}

Source GetFlagSource(std::string_view name) {
  std::lock_guard lock(GetRegistryMutex());
  auto it = GetRegistryIndex().find(std::string(name));
  if (it == GetRegistryIndex().end()) {
    return Source::kDefault;
  }
  return GetRegistryStorage()[it->second].source;
}

std::vector<std::string> ListFlags() {
  std::lock_guard lock(GetRegistryMutex());
  std::vector<std::string> result;
  result.reserve(GetRegistryStorage().size());
  for (const auto& entry : GetRegistryStorage()) {
    result.push_back(entry.name);
  }
  rex::ColdSortWhole(result.begin(), result.end());
  return result;
}

std::vector<std::string> ListFlagsByCategory(std::string_view category) {
  std::lock_guard lock(GetRegistryMutex());
  std::vector<std::string> result;
  for (const auto& entry : GetRegistryStorage()) {
    if (entry.category == category) {
      result.push_back(entry.name);
    }
  }
  rex::ColdSortWhole(result.begin(), result.end());
  return result;
}

std::vector<std::string> ListFlagsByLifecycle(Lifecycle lc) {
  std::lock_guard lock(GetRegistryMutex());
  std::vector<std::string> result;
  for (const auto& entry : GetRegistryStorage()) {
    if (entry.lifecycle == lc) {
      result.push_back(entry.name);
    }
  }
  rex::ColdSortWhole(result.begin(), result.end());
  return result;
}

const FlagEntry* GetFlagInfo(std::string_view name) {
  // Pointer is invalidated by any subsequent registry call.
  std::lock_guard lock(GetRegistryMutex());
  auto it = GetRegistryIndex().find(std::string(name));
  if (it == GetRegistryIndex().end()) {
    return nullptr;
  }
  return &GetRegistryStorage()[it->second];
}

template <>
bool Query<bool>(std::string_view name) {
  std::string v = GetFlagByName(name);
  return rex::string::from_string<bool>(v, false);
}

template <>
int32_t Query<int32_t>(std::string_view name) {
  std::string v = GetFlagByName(name);
  int32_t out = 0;
  std::from_chars(v.data(), v.data() + v.size(), out);
  return out;
}

template <>
int64_t Query<int64_t>(std::string_view name) {
  std::string v = GetFlagByName(name);
  int64_t out = 0;
  std::from_chars(v.data(), v.data() + v.size(), out);
  return out;
}

template <>
uint32_t Query<uint32_t>(std::string_view name) {
  std::string v = GetFlagByName(name);
  uint32_t out = 0;
  std::from_chars(v.data(), v.data() + v.size(), out);
  return out;
}

template <>
uint64_t Query<uint64_t>(std::string_view name) {
  std::string v = GetFlagByName(name);
  uint64_t out = 0;
  std::from_chars(v.data(), v.data() + v.size(), out);
  return out;
}

template <>
double Query<double>(std::string_view name) {
  std::string v = GetFlagByName(name);
  double out = 0.0;
  ParseDouble(v, out);
  return out;
}

template <>
std::string Query<std::string>(std::string_view name) {
  return GetFlagByName(name);
}

std::vector<std::string> GetPendingRestartFlags() {
  std::lock_guard lock(GetRegistryMutex());
  return GetPendingRestartStorage();
}

void ClearPendingRestartFlags() {
  std::lock_guard lock(GetRegistryMutex());
  GetPendingRestartStorage().clear();
}

void ResetToDefault(std::string_view name) {
  std::lock_guard lock(GetRegistryMutex());
  auto it = GetRegistryIndex().find(std::string(name));
  if (it == GetRegistryIndex().end()) {
    return;
  }
  auto& entry = GetRegistryStorage()[it->second];
  entry.setter(entry.default_value);
  entry.source = Source::kDefault;
}

void ResetAllToDefaults() {
  std::lock_guard lock(GetRegistryMutex());
  for (auto& entry : GetRegistryStorage()) {
    entry.setter(entry.default_value);
    entry.source = Source::kDefault;
  }
}

bool HasNonDefaultValue(std::string_view name) {
  std::lock_guard lock(GetRegistryMutex());
  auto it = GetRegistryIndex().find(std::string(name));
  if (it == GetRegistryIndex().end()) {
    return false;
  }
  const auto& entry = GetRegistryStorage()[it->second];
  return entry.getter() != entry.default_value;
}

std::vector<std::string> ListModifiedFlags() {
  std::lock_guard lock(GetRegistryMutex());
  std::vector<std::string> result;
  for (const auto& entry : GetRegistryStorage()) {
    if (entry.getter() != entry.default_value) {
      result.push_back(entry.name);
    }
  }
  return result;
}

// Serialize the cvar registry to TOML. When `preserve_keys` is non-null, the
// listed cvars are written even if they are currently at their default value.
// SaveConfig uses this to keep keys that an external config file (for example
// one written by the launcher) already had, so saving from the in-game menu
// does not silently drop them.
std::string SerializeCvars(const std::set<std::string>* preserve_keys) {
  std::lock_guard lock(GetRegistryMutex());
  std::string result;
  for (const auto& entry : GetRegistryStorage()) {
    const bool preserved =
        preserve_keys != nullptr && preserve_keys->count(entry.name) != 0;
    if (entry.getter() != entry.default_value || preserved) {
      const std::string &name = entry.name;
      if (entry.type == FlagType::String) {
        result += name + " = " + FormatTomlString(entry.getter()) + "\n";
      } else {
        result += name + " = " + entry.getter() + "\n";
      }
    }
  }
  return result;
}

std::string SerializeToTOML() {
  return SerializeCvars(nullptr);
}

std::string SerializeToTOML(std::string_view category) {
  std::lock_guard lock(GetRegistryMutex());
  std::string result;
  for (const auto& entry : GetRegistryStorage()) {
    if (entry.category == category && entry.getter() != entry.default_value) {
      if (entry.type == FlagType::String) {
        result += entry.name + " = " + FormatTomlString(entry.getter()) + "\n";
      } else {
        result += entry.name + " = " + entry.getter() + "\n";
      }
    }
  }
  return result;
}

void RegisterChangeCallback(std::string_view name, ChangeCallback callback) {
  std::lock_guard lock(GetRegistryMutex());
  GetCallbackStorage()[std::string(name)].push_back(std::move(callback));
}

void UnregisterChangeCallbacks(std::string_view name) {
  std::lock_guard lock(GetRegistryMutex());
  GetCallbackStorage().erase(std::string(name));
}

//=============================================================================
// Initialization
//=============================================================================

std::vector<std::string> Init(int argc, char** argv) {
#if defined(__SWITCH__)
  // Port 1498 (host code round, 2026-12-27): cvar_args.h reads the command line as CLI11 does below, without its 210 KB.
  std::vector<std::string> arguments;
  for (int i = 1; i < argc; ++i) arguments.emplace_back(argv && argv[i] ? argv[i] : "");
  std::vector<std::string> unrecognized;
  if (!arguments.empty()) {
    auto& entries = GetRegistryStorage();
    args::Parsed parsed = args::Parse(arguments, [&entries](std::string_view name, bool& flag, size_t& index) {
      for (size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].name != name) continue;
        flag = entries[i].type == FlagType::Boolean;
        index = i;
        return true;
      }
      return false;
    });
    if (parsed.error.empty()) {
      parsed.error = args::Apply(
          parsed, [&entries](size_t i) -> std::string_view { return entries[i].name; },
          [&entries](size_t i, const std::string& value) { ApplyFromSource(entries[i], value, Source::kCommandLine); });
    }
    if (!parsed.error.empty()) fprintf(stderr, "cvar: CLI11  parse error: %s\n", parsed.error.c_str());
    unrecognized = std::move(parsed.remaining);
  }
#else
  CLI::App app{"", ""};
  app.allow_extras();

  // pacman-nx (2026-11-03, 72c28ced): only the cvars the command line names. CLI11 checks each new option against every
  // one before it, and each machine-made hot copy has a cvar: with 5,649 copies this loop held the console's main thread
  // for about 90 s at every start, and a homebrew launch names none of them.
  std::unordered_set<std::string_view> named;
  for (int i = 1; i < argc; ++i) {
    if (!argv || !argv[i]) continue;
    std::string_view arg(argv[i]);
    if (!arg.starts_with("--")) continue;
    arg.remove_prefix(2);
    arg = arg.substr(0, arg.find('='));
    named.insert(arg);
    if (arg.starts_with("no-")) named.insert(arg.substr(3));
  }

  for (auto& entry : GetRegistryStorage()) {
    if (!named.contains(std::string_view(entry.name))) continue;
    if (entry.type == FlagType::Boolean) {
      app.add_flag_function(
          "--" + entry.name + ",!--no-" + entry.name,
          [&entry](int64_t count) {
            ApplyFromSource(entry, count > 0 ? "true" : "false", Source::kCommandLine);
          },
          entry.description);
    } else {
      app.add_option_function<std::string>(
          "--" + entry.name,
          [&entry](const std::string& val) { ApplyFromSource(entry, val, Source::kCommandLine); },
          entry.description);
    }
  }

  // Homebrew loaders do not always pass a program name: an emulator (Ryujinx) starts NROs with argv[0] = null,
  // and CLI11 takes strlen(argv[0]). Null entries become empty strings.
  static char empty[] = "";
  std::vector<char*> arguments;
  for (int i = 0; i < argc; ++i) arguments.push_back(argv && argv[i] ? argv[i] : empty);
  if (arguments.empty()) arguments.push_back(empty);
  try {
    app.parse(int(arguments.size()), arguments.data());
  } catch (const CLI::ParseError& e) {
    // TODO(tomc): dumb workaround for the stupid chicken and its egg.
    //             dont call rex logging funcs here for now.
    fprintf(stderr, "cvar: CLI11  parse error: %s\n", e.what());
  }
  const std::vector<std::string> unrecognized = app.remaining();
#endif

  // Stash unrecognized --options for cvars that register later. Supported
  // forms: --name=value, --name (true), --no-name (false); a separated
  // "--name value" pair is ambiguous with a positional, so never consumed.
  std::vector<std::string> positional;
  for (const auto& arg : unrecognized) {
    std::string_view view(arg);
    if (!view.starts_with("--")) {
      positional.push_back(arg);
      continue;
    }
    view.remove_prefix(2);
    std::string name;
    std::string value = "true";
    if (auto eq = view.find('='); eq != std::string_view::npos) {
      name.assign(view.substr(0, eq));
      value.assign(view.substr(eq + 1));
    } else if (view.starts_with("no-")) {
      name.assign(view.substr(3));
      value = "false";
    } else {
      name.assign(view);
    }
    std::lock_guard lock(GetRegistryMutex());
    GetPendingValuesStorage()[name].cmdline = std::move(value);
  }
  g_init_done = true;
  return positional;
}

void LoadConfigString(std::string_view toml_text, std::string_view origin) {
  try {
    auto config = toml::parse(toml_text, origin);
    ApplyTomlTable(config, "", true);
    REXLOG_DEBUG("Loaded config from {}", origin);
  } catch (const toml::parse_error& err) {
    REXLOG_ERROR("Failed to parse config {}: {}", origin, err.what());
  }
}

[[gnu::cold]] std::string ValueWithoutConfigFile(std::string_view name) {
  const auto& built_in = GetBuiltInStorage();
  for (auto it = built_in.rbegin(); it != built_in.rend(); ++it) {  // (the last one said counts, as at the start)
    if (it->first == name) return it->second;
  }
  const FlagEntry* const entry = GetFlagInfo(name);
  return entry ? entry->default_value : std::string();
}

namespace {
std::string g_config_error;  // port 193: LoadConfig's last parse failure, empty when none
}  // namespace

void LoadConfig(const std::filesystem::path& config_path) {
  if (rex::filesystem::Missing(config_path)) {
    REXLOG_DEBUG("Config file not found: {}", config_path.string());
    return;
  }

  try {
    auto config = toml::parse_file(config_path.string());
    ApplyTomlTable(config, "");
    REXLOG_DEBUG("Loaded config from {}", config_path.string());
  } catch (const toml::parse_error& err) {
    REXLOG_ERROR("Failed to parse config {}: {}", config_path.string(), err.what());
    // renut-ultimate (2026-11-20, port 193): TFU-nx's of 2026-11-12, as S4ep1-nx carries it
    // (github.com/FurryLilManChild/S4ep1-nx, GPL-3.0, 0.5.1). The config loads before the log opens, so the line above
    // was lost and a toml with one duplicate key silently applied nothing (TFU's first Switch test ran on defaults).
    // stderr is open from the start (kept in memory with logging off, port 183, and in a crash report), and the reason
    // is kept for the app to log again once the log is up (rex_app.cpp).
    std::fprintf(stderr, "CONFIG NOT LOADED: %s: %s (line %u)\n", config_path.string().c_str(),
                 std::string(err.description()).c_str(), static_cast<unsigned>(err.source().begin.line));
    std::fflush(stderr);
    g_config_error = config_path.string() + ": " + std::string(err.description()) + " (line " +
                     std::to_string(err.source().begin.line) + ")";
  }
}

const std::string& LastConfigError() {
  return g_config_error;
}

void ApplyEnvironment() {
  int count = 0;
  for (auto& entry : GetRegistryStorage()) {
    std::string env_name = FlagNameToEnvVar(entry.name);
    auto env_value = rex::platform::env::get(env_name);
    if (!env_value.has_value()) {
      continue;
    }
    if (!Outranks(Source::kEnvironment, entry)) {
      REXLOG_DEBUG("Env: {} ignored, already set on the command line", entry.name);
      continue;
    }
    if (ApplyFromSource(entry, *env_value, Source::kEnvironment)) {
      REXLOG_DEBUG("Env: {} = {} (from {})", entry.name, *env_value, env_name);
      ++count;
    } else {
      REXLOG_WARN("Env: failed to parse {} = {}", env_name, *env_value);
    }
  }

  if (count > 0) {
    REXLOG_INFO("Applied {} environment variable override(s)", count);
  }
}

void FinalizeInit() {
  std::lock_guard lock(g_mutex);
  g_finalized = true;
  for (const auto& [name, values] : GetPendingValuesStorage()) {
    (void)values;
    REXLOG_WARN("Config: unknown cvar '{}'", name);
  }
  REXLOG_DEBUG("cvar: initialization finalized");
}

bool IsFinalized() {
  return g_finalized;
}

void SaveConfig(const std::filesystem::path& config_path) {
  // Preserve keys from the existing config file so saving here does not drop
  // cvars that are currently at their default value (for example ones written
  // by the launcher) and does not discard keys the registry does not own.
  std::set<std::string> preserve_keys;
  std::vector<std::pair<std::string, std::string>> preserved_unknowns;
  if (!rex::filesystem::Missing(config_path)) {
    try {
      for (const auto& [key, value] : toml::parse_file(config_path.string())) {
        if (value.is_table()) {
          continue;  // leave TOML sections as-is; only scalar cvars are merged
        }
        std::string name(key);
        std::lock_guard lock(GetRegistryMutex());
        preserve_keys.insert(name);
        if (GetRegistryIndex().find(name) == GetRegistryIndex().end()) {
          const std::string value_text = FormatTomlNode(value);
          if (!value_text.empty()) {
            preserved_unknowns.emplace_back(name, value_text);
          }
        }
      }
    } catch (const toml::parse_error&) {
      // An unparseable existing config is not preserved.
    }
  }

  std::string content = SerializeCvars(&preserve_keys);
  for (const auto& [name, text] : preserved_unknowns) {
    content += name + " = " + text + "\n";
  }

  if (content.empty()) {
    REXLOG_DEBUG("SaveConfig: no flags to save");
    return;
  }

  try {
    std::ofstream file(config_path);
    if (!file) {
      REXLOG_ERROR("SaveConfig: failed to open {}", config_path.string());
      return;
    }
    file << "# Auto-generated cvar configuration\n";
    file << content;
    REXLOG_INFO("Saved config to {}", config_path.string());
  } catch (const std::exception& e) {
    REXLOG_ERROR("SaveConfig: {}", e.what());
  }
}

namespace testing {

ScopedLifecycleOverride::ScopedLifecycleOverride() {
  g_lifecycle_override = true;
}

ScopedLifecycleOverride::~ScopedLifecycleOverride() {
  g_lifecycle_override = false;
}

void ResetAllForTesting() {
  ResetAllToDefaults();
  ClearPendingRestartFlags();
  GetPendingValuesStorage().clear();
  g_init_done = false;
  g_finalized = false;
}

}  // namespace testing

}  // namespace rex::cvar
