/**
 * @file    rex/ppc/export_records.h
 * @brief   Port 1926 (host code round, 2026-12-28): the kernel's exports as records of the program, found without a table made at the start.
 *
 * An export's name and function were put into a vector by a constructor each (2,900 calls of 20 bytes of code, 64 KB of heap), and a stub's name
 * stood in the program's data with the seven letters "__imp__" in front and up to seven bytes of alignment behind. Now each is one record in the
 * section rex_exports: the function, whether a stub has been called, its name without "__imp__". Nothing runs for it at the start; a game that
 * asks for an export by its number (XexGetProcedureAddress; each answer is kept) has the records read then.
 * Only where the linker gives the bounds of a section (as rex/cvar.h): the other builds keep the constructors.
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstring>

#ifndef REX_EXPORT_RECORDS
#if defined(__SWITCH__)
#define REX_EXPORT_RECORDS 1
#else
#define REX_EXPORT_RECORDS 0
#endif
#endif

namespace rex::ppc::detail {

/// The bytes that a name takes in a StubName, its end included: without "__imp__".
template <size_t M>
constexpr size_t StubLength(const char (&full)[M]) {
  constexpr char kImp[] = "__imp__";
  if (M < sizeof kImp) return M;
  for (size_t i = 0; i + 1 < sizeof kImp; ++i)
    if (full[i] != kImp[i]) return M;
  return M - (sizeof kImp - 1);
}

/// A stub's name. `seen` says that it has been called; the bytes behind it are read from its address alone (StubPrefixOf, StubNameOf).
template <size_t N>
struct StubName {
  std::atomic<bool> seen{false};
  bool imp;      // "__imp__" goes in front
  char text[N];  // (not `name`: a macro's parameter)

  template <size_t M>
  constexpr StubName(const char (&full)[M]) : imp(M != N), text{} {
    static_assert(M >= N);
    for (size_t i = 0; i < N; ++i) text[i] = full[M - N + i];
  }
};
static_assert(sizeof(std::atomic<bool>) == 1 && offsetof(StubName<8>, imp) == 1 && offsetof(StubName<8>, text) == 2);

inline const char* StubNameOf(const std::atomic<bool>* seen) { return reinterpret_cast<const char*>(seen) + 2; }
inline const char* StubPrefixOf(const std::atomic<bool>* seen) { return reinterpret_cast<const char*>(seen)[1] ? "__imp__" : ""; }

/// One record of the section rex_exports.
template <typename Func, size_t N>
struct ExportRecord {
  Func* func;
  StubName<N> stub;
};

/// The function of the export `name` among the records from `at` to `end`, null if there is none. A record is as long as its name makes it;
/// between the source files' parts the linker may leave zeroes.
template <typename Func>
Func* FindExport(const char* at, const char* end, const char* name) {
  constexpr size_t kText = sizeof(Func*) + 2, kStep = alignof(Func*);
  const bool imp = !std::strncmp(name, "__imp__", 7);
  if (imp) name += 7;
  while (at < end) {
    Func* func;
    std::memcpy(&func, at, sizeof func);
    if (!func) {
      at += kStep;
      continue;
    }
    const char* const text = at + kText;
    if (bool(at[sizeof(Func*) + 1]) == imp && !std::strcmp(text, name)) return func;
    at += (kText + std::strlen(text) + 1 + kStep - 1) & ~(kStep - 1);
  }
  return nullptr;
}

}  // namespace rex::ppc::detail
