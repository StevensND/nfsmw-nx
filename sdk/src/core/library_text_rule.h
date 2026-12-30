/**
 * @file    library_text_rule.h
 * @brief   Port 1925 (host code round, 2026-12-28): wcsftime() made of strftime(), for library_text_switch.cpp. Pure; tools/tests/library_wide_time_test.cpp.
 */
#pragma once

#include <cstddef>
#include <ctime>

namespace rex::library_text {

/// wcsftime: the format's own text as it stands, each conversion made by `narrow` (strftime) in the room that is left and spread to wide
/// characters. The same count, the same text, 0 where it does not fit.
template <typename Narrow>
size_t WideTime(wchar_t* s, size_t max, const wchar_t* format, const std::tm* t, Narrow narrow) {
  if (!max) return 0;
  const size_t room = max - 1;  // (without the end)
  size_t n = 0;
  while (*format) {
    if (*format != L'%') {
      if (n >= room) return 0;
      s[n++] = *format++;
      continue;
    }
    // One conversion as newlib reads it: 0 or +, a width, E or O, its letter. In front of it a letter of ours, so that one without text (a
    // clock without a zone's name) is not taken for one that does not fit.
    char one[32] = {'-', '%'};
    size_t k = 2;
    ++format;
    if (*format == L'0' || *format == L'+') one[k++] = char(*format++);
    if (*format != L'0')
      for (; *format >= L'0' && *format <= L'9'; ++format)
        if (k < 22) one[k++] = char(*format);  // (twenty digits are more than any room)
    if (*format == L'E' || *format == L'O') one[k++] = char(*format++);
    if (!*format) break;  // (a lone % at the end)
    const wchar_t letter = *format++;
    if (letter < 0x20 || letter > 0x7E) continue;  // (no conversion: nothing, as with every letter strftime does not know)
    one[k] = char(letter);
    // max - n wide characters hold four times as many narrow ones: made in place, then spread from the end.
    static_assert(sizeof(wchar_t) >= 2);
    char* const text = reinterpret_cast<char*>(s + n);
    const size_t made = narrow(text, room - n + 2, one, t);
    if (!made) return 0;
    for (size_t i = made - 1; i; --i) s[n + i - 1] = wchar_t(static_cast<unsigned char>(text[i]));
    n += made - 1;
  }
  s[n] = L'\0';
  return n;
}

}  // namespace rex::library_text
