// Port 1925 (renut-ultimate, host code round, 2026-12-28): one printf and one scanf of each kind in the program.
//
// newlib has every one of them twice: _svfprintf_r and _svfiprintf_r are one source, the second without the floating-point conversions, for
// siprintf and its like. The program itself calls the first; strftime() and tzset() call the second (sniprintf, siscanf), so both were in every
// NRO. The link sends the second here (--wrap, sdk/cmake/rexglue_switch.cmake) and here it is the first: the same source and the same text for
// every conversion the second knows.
//
// wcsftime() is only reached by libstdc++'s facet that writes a time to a wide stream. It brought a third printf, the one for wide characters
// (swprintf): here it is strftime(), whose result is spread (library_text_rule.h). A program that calls swprintf itself still gets the
// library's.
//
// REXGLUE_SWITCH_LIBRARY_CALLS=OFF (CMake): without this file and without the link's --wrap, every call is the library's.
//
// Not in the link-time optimisation (app/CMakeLists.txt, _banjo_sdk_no_lto): the link must see the __wrap_ functions as ordinary ones.
#include <cstdarg>
#include <cstdio>
#include <ctime>

#include "library_text_rule.h"

extern "C" {
int _svfprintf_r(struct _reent*, FILE*, const char*, va_list);
int _vfprintf_r(struct _reent*, FILE*, const char*, va_list);
int __ssvfscanf_r(struct _reent*, FILE*, const char*, va_list);
int __svfscanf_r(struct _reent*, FILE*, const char*, va_list);

int __wrap__svfiprintf_r(struct _reent* r, FILE* f, const char* format, va_list ap) { return _svfprintf_r(r, f, format, ap); }
int __wrap__vfiprintf_r(struct _reent* r, FILE* f, const char* format, va_list ap) { return _vfprintf_r(r, f, format, ap); }
int __wrap___ssvfiscanf_r(struct _reent* r, FILE* f, const char* format, va_list ap) { return __ssvfscanf_r(r, f, format, ap); }
int __wrap___svfiscanf_r(struct _reent* r, FILE* f, const char* format, va_list ap) { return __svfscanf_r(r, f, format, ap); }

size_t __wrap_wcsftime(wchar_t* s, size_t max, const wchar_t* format, const std::tm* t) {
  return rex::library_text::WideTime(s, max, format, t, [](char* to, size_t room, const char* one, const std::tm* when) {
    return std::strftime(to, room, one, when);
  });
}
}
