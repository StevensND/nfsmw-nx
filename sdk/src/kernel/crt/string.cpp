/**
 * @file        kernel/crt/string.cpp
 *
 * @brief       Native string operation hooks -- replaces recompiled PPC
 *              implementations of strncmp, strchr, lstrlenA, etc.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 * @license     BSD 3-Clause License
 */
#include <cstring>

#include <rex/platform.h>

#if !REX_PLATFORM_WIN32
#include <strings.h>
#endif

#include <rex/hook.h>
#include <rex/string.h>
#include <rex/system/xmemory.h>  // port 1737: MarkExportWrite

namespace rex::kernel::crt {

// Port 1737: the hooks that write mark the store cards of what they wrote, as the game's own routines' stores would have
// (crt/memory.cpp's do since 2026-10-19).
using rex::memory::MarkExportWrite;

// Port 1745 (2026-12-27): every hook here gives the game what its own library's function gives (Visual C++ 2005 and later, the CRT the XDK
// links into a title): the order of two texts, the letter looked for, the bytes written and no others, the error codes. A title's size_t
// has 32 bits, whatever is in the upper half of its register: uint32_t here. Letters of wide texts are big-endian: equal ones may be
// compared as they lie, an order or a letter from a register needs them turned. tools/tests/crt_strings_test.py has the rules as a plain
// model and runs hooks, model and the PC's library side by side.
constexpr int kEinval = 22, kErange = 34, kTruncated = 80;  // (errno.h's EINVAL, ERANGE, STRUNCATE)
constexpr uint32_t kTruncate = 0xFFFFFFFFu;                 // (_TRUNCATE: "as much as fits")
constexpr int kNlsCompareError = 0x7FFFFFFF;                // (_NLSCMPERROR)
static inline uint16_t Letter(int16_t stored) { return __builtin_bswap16(static_cast<uint16_t>(stored)); }

// ---------------------------------------------------------------------------
// C string operations
// ---------------------------------------------------------------------------

static int native_strncmp(const char* s1, const char* s2, uint32_t n) {
  return std::strncmp(s1, s2, n);
}

static char* native_strncpy(char* dst, const char* src, uint32_t n) {
#if REX_PLATFORM_WIN32
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
  std::strncpy(dst, src, n);  // (writes all n: zeroes behind a shorter text)
  MarkExportWrite(dst, n);
  return dst;
}

static char* native_strchr(const char* s, int c) {
  return const_cast<char*>(std::strchr(s, c));
}

static char* native_strstr(const char* haystack, const char* needle) {
  return const_cast<char*>(std::strstr(haystack, needle));
}

static char* native_strrchr(const char* s, int c) {
  return const_cast<char*>(std::strrchr(s, c));
}

static char* native_strtok(char* s, const char* delim) {
  // Port 1745: a place for each thread, as the library has it (it was one for all: two threads took each other's texts apart).
  static constinit thread_local char* context = nullptr;
  char* at = s ? s : context;
  if (!at)
    return nullptr;
  char* const token = at + std::strspn(at, delim);
  at = token + std::strcspn(token, delim);
  if (*at) {
    *at = '\0';
    MarkExportWrite(at++, 1);
  }
  context = at;
  return at == token ? nullptr : token;
}

static int native_stricmp(const char* s1, const char* s2) {
#if REX_PLATFORM_WIN32
  return _stricmp(s1, s2);
#else
  return strcasecmp(s1, s2);
#endif
}

// Port 1745: no text to copy leaves an empty one, and a text too long is copied as far as there is room before it is taken back (its first
// letter only), both as the library does it. The same code on the PC, whose own strcpy_s ends the program at an error.
static int native_strcpy_s(char* dst, uint32_t dstsz, const char* src) {
  if (!dst || dstsz == 0)
    return kEinval;
  if (!src) {
    dst[0] = '\0';
    MarkExportWrite(dst, 1);
    return kEinval;
  }
  const char* const end = static_cast<const char*>(std::memchr(src, 0, dstsz));
  const size_t bytes = end ? size_t(end - src) + 1 : dstsz;
  std::memcpy(dst, src, bytes);
  if (!end)
    dst[0] = '\0';
  MarkExportWrite(dst, bytes);
  return end ? 0 : kErange;
}

// ---------------------------------------------------------------------------
// Win32 string functions (lstr*)
// ---------------------------------------------------------------------------

static int native_lstrlenA(const char* s) {
  return s ? static_cast<int>(std::strlen(s)) : 0;
}

static char* native_lstrcpyA(char* dst, const char* src) {
  // Unbounded by guest contract.
#if REX_PLATFORM_WIN32
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
  const size_t bytes = std::strlen(src) + 1;
  std::strcpy(dst, src);
  MarkExportWrite(dst, bytes);
  return dst;
}

static char* native_lstrcpynA(char* dst, const char* src, int maxlen) {
  if (maxlen <= 0)
    return dst;
  // Port 1745: the text and its 0, nothing behind them (it filled the rest up to maxlen with zeroes, as strncpy does).
  const size_t room = static_cast<size_t>(maxlen) - 1;
  const char* const end = static_cast<const char*>(std::memchr(src, 0, room));
  const size_t bytes = end ? size_t(end - src) : room;
  std::memmove(dst, src, bytes);
  dst[bytes] = '\0';
  MarkExportWrite(dst, bytes + 1);
  return dst;
}

static char* native_lstrcatA(char* dst, const char* src) {
  // Unbounded by guest contract.
#if REX_PLATFORM_WIN32
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
  char* const end = dst + std::strlen(dst);
  const size_t bytes = std::strlen(src) + 1;
  std::strcat(dst, src);
  MarkExportWrite(end, bytes);
  return dst;
}

static int native_lstrcmpiA(const char* s1, const char* s2) {
#if REX_PLATFORM_WIN32
  return _stricmp(s1, s2);
#else
  return strcasecmp(s1, s2);
#endif
}

// ---------------------------------------------------------------------------
// C UTF-16 Widestring functions (int16_t*)
// ---------------------------------------------------------------------------

static uint32_t native_wcslen(const int16_t* str) {
  const int16_t* last = str;
  while (*last++)
    ;
  return last - str - 1;
}

// Port 1745: -1, 0 or 1 by the first two letters that differ, as unsigned numbers (they were compared unturned and signed: "a" and U+0100 the
// wrong way round, and every letter whose low byte is 80 or more).
static int native_wcscmp(const int16_t* lhs, const int16_t* rhs) {
  while (*lhs && (*lhs == *rhs)) {
    lhs++;
    rhs++;
  }
  return int(Letter(*lhs) > Letter(*rhs)) - int(Letter(*lhs) < Letter(*rhs));
}

// Port 1738: the count is a size_t of the game's (it was an int: 0xFFFFFFFF, "all of it", compared nothing and said equal).
// Port 1745: the difference of the first two letters that differ (the library's wcsncmp gives that itself, not its sign).
static int native_wcsncmp(const int16_t* lhs, const int16_t* rhs, uint32_t count) {
  for (; count > 0; count--, lhs++, rhs++) {
    if (*lhs != *rhs)
      return int(Letter(*lhs)) - int(Letter(*rhs));

    if (*lhs == L'\0')
      return 0;
  }

  return 0;
}

// (in the C locale, which a title starts in: wcscmp's order)
static int native_wcscoll(const int16_t* lhs, const int16_t* rhs) {
  if (lhs && rhs)
    return native_wcscmp(lhs, rhs);
  return kNlsCompareError;  // (port 1745; it was 22, errno's value and not the function's)
}

// Port 1745: the letter comes in a register, the text lies big-endian: turned once (neither function found a letter but 0 and those of two
// equal bytes). A 0 finds the end of the text in both.
static int16_t* native_wcschr(const int16_t* str, int16_t letter) {
  const int16_t ch = static_cast<int16_t>(Letter(letter));
  while (*str && *str != ch)
    str++;

  return (*str == ch) ? (int16_t*)str : 0;
}

static int16_t* native_wcsrchr(const int16_t* str, int16_t letter) {
  const int16_t ch = static_cast<int16_t>(Letter(letter));
  const int16_t* res = 0;

  for (; *str; str++)
    if (*str == ch)
      res = str;

  return (int16_t*)(ch ? res : str);
}

// Port 1738: destination first, as the game's wcscpy has it (it was source first: the game's source was overwritten).
static int16_t* native_wcscpy(int16_t* dst, const int16_t* src) {
  int16_t* d = dst;

  while ((*d++ = *src++))
    ;
  MarkExportWrite(dst, size_t(d - dst) * 2);

  return dst;
}

// Port 1738: exactly `count` letters, zeroes behind a shorter text (a source of `count` letters or more, or a count of 0, left
// the first loop with a count of -1, and the second wrote zeroes over four thousand million letters).
static int16_t* native_wcsncpy(int16_t* dest, const int16_t* src, uint32_t count) {
  int16_t* d = dest;
  for (; count && *src; --count)
    *d++ = *src++;
  for (; count; --count)
    *d++ = 0;
  MarkExportWrite(dest, size_t(d - dest) * 2);
  return dest;
}

// Port 1745: at most `count` letters and a 0. What does not fit leaves an empty text and ERANGE, with _TRUNCATE the part that fits and
// STRUNCATE (it was the part that fits and ERANGE for both). Nothing at all may be asked for with nothing; a count of 0 needs no source.
static int native_wcsncpy_s(int16_t* dst, uint32_t dstsz, const int16_t* src, uint32_t count) {
  if (!dst && dstsz == 0 && count == 0)
    return 0;
  if (!dst || dstsz == 0)
    return kEinval;
  if (!src) {
    dst[0] = 0;
    MarkExportWrite(dst, 2);
    return count == 0 ? 0 : kEinval;
  }
  for (uint32_t i = 0; i < dstsz; ++i) {
    dst[i] = i == count ? int16_t(0) : src[i];
    if (!dst[i]) {
      MarkExportWrite(dst, (size_t(i) + 1) * 2);
      return 0;
    }
  }
  dst[count == kTruncate ? dstsz - 1 : 0] = 0;
  MarkExportWrite(dst, size_t(dstsz) * 2);
  return count == kTruncate ? kTruncated : kErange;
}

static int16_t* native_wcsstr(const int16_t* dest, const int16_t* src) {
  if (!*src)
    return (int16_t*)dest;

  for (; *dest; dest++) {
    const int16_t* d = dest;
    const int16_t* s = src;

    while (*d && *s && *d == *s) {
      d++;
      s++;
    }

    if (!*s)
      return (int16_t*)dest;
  }

  return 0;
}

}  // namespace rex::kernel::crt

REX_HOOK(rexcrt_strncmp, rex::kernel::crt::native_strncmp)
REX_HOOK(rexcrt_strncpy, rex::kernel::crt::native_strncpy)
REX_HOOK(rexcrt_strchr, rex::kernel::crt::native_strchr)
REX_HOOK(rexcrt_strstr, rex::kernel::crt::native_strstr)
REX_HOOK(rexcrt_strrchr, rex::kernel::crt::native_strrchr)
REX_HOOK(rexcrt_strtok, rex::kernel::crt::native_strtok)
REX_HOOK(rexcrt__stricmp, rex::kernel::crt::native_stricmp)
REX_HOOK(rexcrt_strcpy_s, rex::kernel::crt::native_strcpy_s)
REX_HOOK(rexcrt_lstrlenA, rex::kernel::crt::native_lstrlenA)
REX_HOOK(rexcrt_lstrcpyA, rex::kernel::crt::native_lstrcpyA)
REX_HOOK(rexcrt_lstrcpynA, rex::kernel::crt::native_lstrcpynA)
REX_HOOK(rexcrt_lstrcatA, rex::kernel::crt::native_lstrcatA)
REX_HOOK(rexcrt_lstrcmpiA, rex::kernel::crt::native_lstrcmpiA)
REX_HOOK(rexcrt_wcslen, rex::kernel::crt::native_wcslen)
REX_HOOK(rexcrt_wcscmp, rex::kernel::crt::native_wcscmp)
REX_HOOK(rexcrt_wcsncmp, rex::kernel::crt::native_wcsncmp)
REX_HOOK(rexcrt_wcscoll, rex::kernel::crt::native_wcscoll)
REX_HOOK(rexcrt_wcschr, rex::kernel::crt::native_wcschr)
REX_HOOK(rexcrt_wcsrchr, rex::kernel::crt::native_wcsrchr)
REX_HOOK(rexcrt_wcscpy, rex::kernel::crt::native_wcscpy)
REX_HOOK(rexcrt_wcsncpy, rex::kernel::crt::native_wcsncpy)
REX_HOOK(rexcrt_wcsncpy_s, rex::kernel::crt::native_wcsncpy_s)
REX_HOOK(rexcrt_wcsstr, rex::kernel::crt::native_wcsstr)
