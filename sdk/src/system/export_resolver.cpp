/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <rex/assert.h>
#include <rex/math.h>
#include <rex/string.h>
#include <rex/system/export_resolver.h>

namespace rex::runtime {

ExportResolver::Table::Table(const std::string_view module_name,
                             const std::vector<Export*>* exports_by_ordinal)
    : exports_by_ordinal_(exports_by_ordinal) {
  module_name_ = rex::string::utf8_find_base_name_from_guest_path(module_name);
}

ExportResolver::ExportResolver() = default;

ExportResolver::~ExportResolver() = default;

void ExportResolver::RegisterTable(const std::string_view module_name,
                                   const std::vector<rex::runtime::Export*>* exports) {
  // Port 1468 (host code round, 2026-12-27; idea 6663): the exports by name (one table a module and one of all, both sorted
  // here at every start) are gone: nothing asked for them, every look-up is by ordinal.
  tables_.emplace_back(module_name, exports);
}

Export* ExportResolver::GetExportByOrdinal(const std::string_view module_name, uint16_t ordinal) {
  for (const auto& table : tables_) {
    if (rex::string::utf8_starts_with_case(module_name, table.module_name())) {
      if (ordinal >= table.exports_by_ordinal().size()) {
        return nullptr;
      }
      return table.exports_by_ordinal().at(ordinal);
    }
  }
  return nullptr;
}

void ExportResolver::SetVariableMapping(const std::string_view module_name, uint16_t ordinal,
                                        uint32_t value) {
  auto export_entry = GetExportByOrdinal(module_name, ordinal);
  assert_not_null(export_entry);
  export_entry->tags |= ExportTag::kImplemented;
  export_entry->variable_ptr = value;
}

}  // namespace rex::runtime
