/**
 * @file        core/cvar_table.h
 * @brief       From a cvar's constant record (rex/cvar.h, REX_CVAR_TABLE) to its entry in the registry. For one source file
 *              of a program: cvar.cpp, and tools/tests/cvar_table_test.cpp.
 *
 * Port 1490 (host code round, 2026-12-27). One setter and one getter for every cvar of the program, by the record's type,
 * where each definition had its own lambdas; they do what those did, type by type.
 */

#pragma once

#include <rex/cvar.h>

#if REX_CVAR_TABLE

#include <charconv>
#include <mutex>
#include <string>
#include <string_view>

namespace rex::cvar {

std::string& Cell<std::string>::Make() {
  static constinit std::mutex making;
  std::lock_guard lock(making);
  if (!made) {
    __atomic_store_n(&made, ::new (static_cast<void*>(place)) std::string(initial), __ATOMIC_RELEASE);
  }
  return *made;
}

std::string FlagText::str() const { return packed_ ? text::Unpack(packed_) : text_; }  // port 1922

template <typename T>
T& At(const FlagDef& def) {
  return static_cast<Cell<T>*>(def.cell)->ref();
}

template <typename T>
bool SetNumber(const FlagDef& def, std::string_view v) {
  T val = 0;
  if (std::from_chars(v.data(), v.data() + v.size(), val).ec != std::errc())
    return false;
  At<T>(def) = val;
  return true;
}

// What the setter and getter lambdas of a definition did, for every type.
inline bool SetFromText(const FlagDef& def, std::string_view v) {
  switch (FlagType(def.type)) {
    case FlagType::Boolean:
      At<bool>(def) = ::rex::string::from_string<bool>(v, false);
      return true;
    case FlagType::Int32:
      return SetNumber<int32_t>(def, v);
    case FlagType::Int64:
      return SetNumber<int64_t>(def, v);
    case FlagType::Uint32:
      return SetNumber<uint32_t>(def, v);
    case FlagType::Uint64:
      return SetNumber<uint64_t>(def, v);
    case FlagType::Double: {
      double val = 0;
      if (!ParseDouble(v, val))
        return false;
      At<double>(def) = val;
      return true;
    }
    case FlagType::String:
      At<std::string>(def) = std::string(v);
      return true;
    case FlagType::Command:
      return false;
  }
  return false;
}

inline std::string TextOf(const FlagDef& def) {
  switch (FlagType(def.type)) {
    case FlagType::Boolean:
      return At<bool>(def) ? "true" : "false";
    case FlagType::Int32:
      return std::to_string(At<int32_t>(def));
    case FlagType::Int64:
      return std::to_string(At<int64_t>(def));
    case FlagType::Uint32:
      return std::to_string(At<uint32_t>(def));
    case FlagType::Uint64:
      return std::to_string(At<uint64_t>(def));
    case FlagType::Double:
      return std::to_string(At<double>(def));
    case FlagType::String:
      return At<std::string>(def);
    case FlagType::Command:
      return "<command>";
  }
  return {};
}

inline std::string DefaultText(const FlagDef& def) {
  switch (FlagDefault(def.initial_kind)) {
    case FlagDefault::kText:
      return def.initial.text;
    case FlagDefault::kSigned:
      if (FlagType(def.type) == FlagType::Boolean)
        return def.initial.s ? "true" : "false";
      return std::to_string(def.initial.s);
    case FlagDefault::kUnsigned:
      return std::to_string(def.initial.u);
    case FlagDefault::kDouble:
      return std::to_string(def.initial.d);
  }
  return {};
}

inline const FlagDef* NextFlag(const void* at, const void* end) {
  // The linker may leave zeroes between the source files' parts of the section; a record starts with its length.
  for (auto p = static_cast<const char*>(at); p < static_cast<const char*>(end); p += alignof(FlagDef)) {
    auto def = reinterpret_cast<const FlagDef*>(p);
    if (def->bytes)
      return def;
  }
  return nullptr;
}

inline FlagEntry EntryOf(const FlagDef& def) {
  FlagEntry e;
  e.name = def.name;
  e.type = FlagType(def.type);
  e.category = def.category;
  e.description = FlagText::Packed(def.description);
  e.setter = [&def](std::string_view v) { return SetFromText(def, v); };
  e.getter = [&def] { return TextOf(def); };
  if (e.type == FlagType::Command) {
    e.command_callback = def.command;
  } else {
    e.command_callback = [](std::string_view) {};
  }
  e.lifecycle = Lifecycle(def.lifecycle_);
  e.is_debug_only = def.debug_only_ != 0;
  e.default_value = DefaultText(def);
  const FlagWord* w = reinterpret_cast<const FlagWord*>(&def + 1);
  const FlagWord* const last = reinterpret_cast<const FlagWord*>(reinterpret_cast<const char*>(&def) + def.bytes);
  while (w < last) {
    const uint64_t tag = w++->tag;
    switch (FlagExtra(tag & 0xFF)) {
      case FlagExtra::kRange:
        e.constraints.min = w[0].number;
        e.constraints.max = w[1].number;
        w += 2;
        break;
      case FlagExtra::kAllowed:
        e.constraints.allowed_values.assign(&w->text, &w->text + (tag >> 8));
        w += tag >> 8;
        break;
      case FlagExtra::kValidator:
        e.constraints.custom_validator = w++->validator;
        break;
      default:
        return e;
    }
  }
  return e;
}

}  // namespace rex::cvar

#endif  // REX_CVAR_TABLE
