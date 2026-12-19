/**
 * @file    rex/system/module_name_rule.h
 * @brief   Port 547 (fnxf_xiii-2, 2026-11-10; hardened): when a module asked for is one already loaded
 *          (KernelState::LoadUserModule). Checked by tools/tests/module_name_rule_test.cpp.
 *
 * The console's loader knows a module by its file name: FF XIII-2 loads its zone DLLs as "%s\z%04d.xex" from more than
 * one place, and the second spelling of the same file is the loaded module. Here the loader matched the whole path, so
 * it loaded the file again, which failed (its address range was the first's) and the zone ran without its code (a game
 * over at once after a Retry in the prologue's battle). With `kernel_module_same_name` a DLL whose file name equals a
 * loaded DLL's (ASCII case folded, after the last '\' or '/') is that module; the executable is never matched so.
 */
#pragma once

#include <string_view>

namespace rex::system {

// The file name of a guest path: what follows its last '\' or '/' (the whole path when it has neither).
constexpr std::string_view ModuleFileName(std::string_view path) {
  size_t at = std::string_view::npos;
  for (size_t i = 0; i < path.size(); ++i)
    if (path[i] == char(0x5C) || path[i] == '/')  // a backslash or a slash
      at = i;
  return at == std::string_view::npos ? path : path.substr(at + 1);
}

// The two paths name the same module file: equal file names, ASCII letters compared without case; empty names never.
constexpr bool SameModuleFile(std::string_view a, std::string_view b) {
  const std::string_view na = ModuleFileName(a), nb = ModuleFileName(b);
  if (na.empty() || na.size() != nb.size())
    return false;
  for (size_t i = 0; i < na.size(); ++i) {
    char x = na[i], y = nb[i];
    if (x >= 'A' && x <= 'Z') x = char(x - 'A' + 'a');
    if (y >= 'A' && y <= 'Z') y = char(y - 'A' + 'a');
    if (x != y)
      return false;
  }
  return true;
}

}  // namespace rex::system
