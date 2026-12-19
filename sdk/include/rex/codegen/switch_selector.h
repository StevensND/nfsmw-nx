// Port 802 (tekken6-nx 24031519): the mask a [[switch_tables]] entry's selector_mask puts on the index register before the
// dispatch (a table indexed by a bit field). One place for the rule: absent, zero or wider than 32 bits = no mask.
#pragma once

#include <cstdint>
#include <optional>

namespace rex::codegen {

constexpr uint32_t kNoSelectorMask = 0xFFFFFFFFu;

// 'value' as the toml gave it (a TOML integer, or nothing). A mask of 0 would send every selector to case 0, and a value
// outside 32 bits is not a mask: both are ignored (the caller warns), so a typo never changes a switch silently.
constexpr uint32_t SelectorMaskOf(std::optional<int64_t> value) {
  if (!value || *value <= 0 || *value > int64_t(0xFFFFFFFFll)) return kNoSelectorMask;
  return uint32_t(*value);
}

constexpr bool SelectorMaskIsValid(std::optional<int64_t> value) {
  return !value || (*value > 0 && *value <= int64_t(0xFFFFFFFFll));
}

}  // namespace rex::codegen
