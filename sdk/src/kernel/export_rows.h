// Port 1470 (host code round, 2026-12-27): a module's export table (export_table.inc) as packed constants: the ordinals, 16 bits each (bit 15: a
// variable), and the names one behind the other. The table was an array of Export objects made one by one by 30 to 40 bytes of code each
// (64 KB of code for xam's 1,740, 10 KB for xbdm's), from strings the image holds in any case.
//
//   namespace {
//   constexpr rex::kernel::ExportRow kRows[] = {
//   #define XE_EXPORT(module, ordinal, name, type) {ordinal, rex::runtime::Export::Type::type, #name}
//   #include "export_table.inc"
//   #undef XE_EXPORT
//   };
//   constexpr auto kPacked = rex::kernel::PackExports<kRows>();
//   }
//   rex::kernel::AddExports(kPacked, my_exports);
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <string_view>
#include <vector>

#include <rex/system/export_resolver.h>

namespace rex::kernel {

struct ExportRow {  // (only at compile time)
  uint32_t ordinal;
  rex::runtime::Export::Type type;
  std::string_view name;
};

template <size_t kCount, size_t kChars>
struct PackedExports {
  std::array<uint16_t, kCount> rows;
  std::array<char, kChars> names;
};

template <const auto& kRows>
consteval auto PackExports() {
  constexpr size_t chars = [] {
    size_t n = 0;
    for (const ExportRow& row : kRows) n += row.name.size() + 1;
    return n;
  }();
  PackedExports<std::size(kRows), chars> packed{};
  size_t i = 0, at = 0;
  for (const ExportRow& row : kRows) {
    if (row.ordinal > 0x7FFF) throw "an ordinal of more than 15 bits";  // (does not compile)
    packed.rows[i++] = uint16_t(row.ordinal | (row.type == rex::runtime::Export::Type::kVariable ? 0x8000u : 0u));
    for (const char c : row.name) packed.names[at++] = c;
    packed.names[at++] = 0;
  }
  return packed;
}

// An Export for every row, for good, and in `exports` at its ordinal unless one is there already.
[[gnu::cold, gnu::noinline]] inline void AddExports(const uint16_t* rows, size_t count, const char* names,
                                                    std::vector<rex::runtime::Export*>& exports) {
  using rex::runtime::Export;
  auto* entry = static_cast<Export*>(::operator new(count * sizeof(Export)));
  for (; count; --count, ++rows, ++entry, names += std::strlen(names) + 1) {
    new (entry) Export(uint16_t(*rows & 0x7FFF), *rows & 0x8000 ? Export::Type::kVariable : Export::Type::kFunction, names);
    assert_true(entry->ordinal < exports.size());
    if (!exports[entry->ordinal]) exports[entry->ordinal] = entry;
  }
}

template <size_t kCount, size_t kChars>
inline void AddExports(const PackedExports<kCount, kChars>& packed, std::vector<rex::runtime::Export*>& exports) {
  AddExports(packed.rows.data(), kCount, packed.names.data(), exports);
}

}  // namespace rex::kernel
