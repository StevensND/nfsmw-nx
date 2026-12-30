/**
 * @file        rex/core/crash_format.h
 * @brief       Port 2073 (tf2rotf-nx, mzy1996, 2026-12-28): the crash report's text without the C library's printf.
 *
 * newlib's vsnprintf reads the locale and its own per-thread state before it looks at the format. In the peer's build that
 * state was not there yet when the game crashed early, so writing the report was a second crash and rex_crash.log never came
 * (only Atmosphere's own report). The author's FormatSafe has just the conversions a report needs. Taken from it, with these
 * mended: a precision or a zero-padded width over 40 wrote past its buffer, a negative number with a precision lost a digit's
 * zero, a '%' at the format's end read on behind it, and a floating-point argument was left in the list for the next one.
 *
 * d i u o x X c s p and %; the flags - and 0, width, precision (both also *), hh h l ll z t j. The flags + # and the blank
 * are read and do nothing. A floating-point number is written as "?". Nothing is allocated, no state is used.
 * REX_CRASH_FORMAT_STDIO (a define) puts vsnprintf back. Tested by tools/tests/crash_format_test.cpp.
 */
#pragma once

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace rex::crash {

// As vsnprintf: the text cut to cap - 1 characters and ended with a 0 (nothing at all for cap 0); how long it would be.
inline int VFormat(char* out, size_t cap, const char* fmt, va_list ap) {
#ifdef REX_CRASH_FORMAT_STDIO
  return std::vsnprintf(out, cap, fmt, ap);
#else
  constexpr int kMost = 4096;  // the widest field: a damaged width does not write for ever
  size_t total = 0;
  const auto put = [&](char c) {
    if (total + 1 < cap) out[total] = c;
    ++total;
  };
  const auto fill = [&](int n, char c) {
    while (n-- > 0) put(c);
  };
  while (*fmt) {
    if (*fmt != '%') {
      put(*fmt++);
      continue;
    }
    const char* const start = fmt++;
    bool left = false, zero = false;
    for (;; ++fmt) {
      if (*fmt == '-') left = true;
      else if (*fmt == '0') zero = true;
      else if (*fmt != '+' && *fmt != ' ' && *fmt != '#') break;
    }
    const auto number = [&](int none) {
      int n = none;
      if (*fmt == '*') {
        n = va_arg(ap, int);
        ++fmt;
      } else {
        for (; *fmt >= '0' && *fmt <= '9'; ++fmt) n = n * 10 + (*fmt - '0') > kMost ? kMost : n * 10 + (*fmt - '0');
      }
      return n > kMost ? kMost : n;
    };
    int width = number(0);
    if (width < 0) {
      left = true;
      width = width < -kMost ? kMost : -width;
    }
    int precision = -1;
    if (*fmt == '.') {
      ++fmt;
      precision = number(0);
    }
    enum { kInt, kChar, kShort, kLong, kLongLong, kSize, kMax } size = kInt;
    if (*fmt == 'h') {
      size = *++fmt == 'h' ? (++fmt, kChar) : kShort;
    } else if (*fmt == 'l') {
      size = *++fmt == 'l' ? (++fmt, kLongLong) : kLong;
    } else if (*fmt == 'z' || *fmt == 't') {
      size = kSize;
      ++fmt;
    } else if (*fmt == 'j') {
      size = kMax;
      ++fmt;
    }

    char digits[24];
    const char* text = digits;
    int length = 0, zeros = 0;
    const char* sign = "";
    const char conversion = *fmt;
    if (conversion) ++fmt;
    switch (conversion) {
      case '%':
        put('%');
        continue;
      case 'c':
        digits[0] = static_cast<char>(va_arg(ap, int));
        length = 1;
        zero = false;
        break;
      case 's':
        text = va_arg(ap, const char*);
        if (!text) text = "(null)";
        while ((precision < 0 || length < precision) && length < (1 << 20) && text[length]) ++length;
        zero = false;
        break;
      case 'd': case 'i': case 'u': case 'o': case 'x': case 'X': case 'p': {
        uint64_t v;
        if (conversion == 'd' || conversion == 'i') {
          int64_t s;
          switch (size) {
            case kChar: s = static_cast<signed char>(va_arg(ap, int)); break;
            case kShort: s = static_cast<short>(va_arg(ap, int)); break;
            case kLong: s = va_arg(ap, long); break;
            case kLongLong: s = va_arg(ap, long long); break;
            case kSize: s = va_arg(ap, ptrdiff_t); break;
            case kMax: s = va_arg(ap, intmax_t); break;
            default: s = va_arg(ap, int); break;
          }
          if (s < 0) sign = "-";
          v = s < 0 ? 0 - static_cast<uint64_t>(s) : static_cast<uint64_t>(s);
        } else if (conversion == 'p') {
          v = reinterpret_cast<uintptr_t>(va_arg(ap, void*));
          sign = "0x";
        } else {
          switch (size) {
            case kChar: v = static_cast<unsigned char>(va_arg(ap, unsigned)); break;
            case kShort: v = static_cast<unsigned short>(va_arg(ap, unsigned)); break;
            case kLong: v = va_arg(ap, unsigned long); break;
            case kLongLong: v = va_arg(ap, unsigned long long); break;
            case kSize: v = va_arg(ap, size_t); break;
            case kMax: v = va_arg(ap, uintmax_t); break;
            default: v = va_arg(ap, unsigned); break;
          }
        }
        const unsigned base = conversion == 'o' ? 8 : conversion == 'x' || conversion == 'X' || conversion == 'p' ? 16 : 10;
        const char* const letters = conversion == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
        char* p = digits + sizeof(digits);
        for (; v || (p == digits + sizeof(digits) && precision != 0); v /= base) *--p = letters[v % base];
        text = p;
        length = static_cast<int>(digits + sizeof(digits) - p);
        if (precision > length) zeros = precision - length;
        if (precision >= 0) zero = false;
        break;
      }
      case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A':
        (void)va_arg(ap, double);
        digits[0] = '?';
        length = 1;
        zero = false;
        break;
      default:  // not one of ours: the format's own text
        for (const char* p = start; p != fmt; ++p) put(*p);
        continue;
    }
    int signs = 0;
    while (sign[signs]) ++signs;
    const int blank = width - signs - zeros - length;
    if (!left && !zero) fill(blank, ' ');
    for (int i = 0; i < signs; ++i) put(sign[i]);
    if (!left && zero) fill(blank, '0');
    fill(zeros, '0');
    for (int i = 0; i < length; ++i) put(text[i]);
    if (left) fill(blank, ' ');
  }
  if (cap) out[total < cap ? total : cap - 1] = 0;
  return static_cast<int>(total);
#endif
}

__attribute__((format(printf, 3, 4))) inline int Format(char* out, size_t cap, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  const int n = VFormat(out, cap, fmt, ap);
  va_end(ap);
  return n;
}

}  // namespace rex::crash
