/**
 * @file        rex/made_at_start.h
 * @brief       A big table that is nearly all zero, made at the program's start instead of lying in the file
 *
 * @remarks     Port 1493 (host code round, 2026-12-27). One element's one field that does not start at zero (a frame number of
 *              UINT64_MAX, a flag of 1) puts the whole table into the program's data: the file holds every byte of it, the
 *              loader reads it and the code swap copies it. `MadeAtStart<T> g_table[n]` has the same elements at the same
 *              places (T's own values, given by T), but its constructor is no constant expression: the table is zero memory
 *              (.bss) and a short loop among the static constructors writes the values. Who reads it does what it did.
 *              Not for a table that something uses before main: a constructor with a priority, a thread one of those starts,
 *              another file's static constructor. They would see zeroes, or be written over.
 */
#pragma once

namespace rex {

template <typename T>
struct MadeAtStart : T {
  // (user-provided and not constexpr: that is the whole point. T() also zeroes what T gives no value: `g_table[i] = {}`.)
  MadeAtStart() noexcept : T() {
    static_assert(sizeof(MadeAtStart) == sizeof(T), "the elements stand where they stood");
  }
};

}  // namespace rex
