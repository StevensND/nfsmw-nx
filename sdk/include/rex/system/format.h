/**
 * @file        kernel/format.h
 * @brief       PPC printf format engine for kernel string exports
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @remarks     Based on Xenia's format_core
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <new>
#include <type_traits>
#include <utility>

#include <rex/assert.h>
#include <rex/memory/utils.h>
#include <rex/ppc/context.h>
#include <rex/ppc/function.h>
#include <rex/types.h>

namespace rex::system::format {

enum FormatState {
  FS_Invalid = 0,
  FS_Unknown,
  FS_Start,
  FS_Flags,
  FS_Width,
  FS_PrecisionStart,
  FS_Precision,
  FS_Size,
  FS_Type,
  FS_End,
};

enum FormatFlags {
  FF_LeftJustify = 1 << 0,
  FF_AddLeadingZeros = 1 << 1,
  FF_AddPositive = 1 << 2,
  FF_AddPositiveAsSpace = 1 << 3,
  FF_AddNegative = 1 << 4,
  FF_AddPrefix = 1 << 5,
  FF_IsShort = 1 << 6,
  FF_IsLong = 1 << 7,
  FF_IsLongLong = 1 << 8,
  FF_IsWide = 1 << 9,
  FF_IsSigned = 1 << 10,
  FF_ForceLeadingZero = 1 << 11,
  FF_InvertWide = 1 << 12,
};

enum ArgumentSize {
  AS_Default = 0,
  AS_Short,
  AS_Long,
  AS_LongLong,
};

//=============================================================================
// format_double helper
//=============================================================================
// Port 1915 (host code round, 2026-12-28; idea 9540): the text of a floating point number as the C library prints it. It went through a
// std::ostringstream, made and thrown away for every number, whose own way ends in the same print with the same format (std::fixed, scientific,
// hexfloat, which has no precision, or defaultfloat; showpoint is '#'). The text's length; it stands in `buffer` when that is below `room`.
[[gnu::noinline]] inline int32_t format_double(char* buffer, size_t room, double value, int32_t precision, uint16_t c, uint32_t flags) {
  if (precision < 0) {
    precision = 6;
  } else if (precision == 0 && c == 'g') {
    precision = 1;
  }
  const bool hex = c == 'a' || c == 'A';
  char format[8];
  char* f = format;
  *f++ = '%';
  if (flags & FF_AddPrefix) *f++ = '#';
  if (!hex) *f++ = '.', *f++ = '*';
  *f++ = char(c);
  *f = '\0';
  return hex ? std::snprintf(buffer, room, format, value) : std::snprintf(buffer, room, format, precision, value);
}

// Port 1915 (idea 9542): the digits of a number below 2^32, at least `precision` of them, written backwards from `end`: where they begin. The
// radix, 8, 10 or 16, is a constant to each loop, not a 64 bit division a digit.
[[gnu::noinline]] inline char* put_digits(char* end, uint32_t value, int32_t radix, int32_t precision, const char* digits) {
  const auto each = [&](auto by) {
    for (; precision > 0 || value != 0; --precision) {
      *--end = digits[value % by];
      value /= by;
    }
    return end;
  };
  return radix == 10   ? each(std::integral_constant<uint32_t, 10>{})
         : radix == 16 ? each(std::integral_constant<uint32_t, 16>{})
                       : each(std::integral_constant<uint32_t, 8>{});
}

// Port 1467 (host code round, 2026-12-27; idea 6654): one format_core for every printf of the kernel. It was a template over
// where the arguments come from and what the text is (narrow, wide, wide and only counted): a copy of 7 to 10 KB for each
// pair a game uses. Now both are asked at run time, and the text goes out in runs (padding, prefix, argument), not letter by
// letter. The same characters, counts and answers (tools/tests/guest_format_test.cpp).

//=============================================================================
// ArgList — the arguments, 8 bytes each, from the registers and then from memory
//=============================================================================
class ArgList {
 public:
  uint32_t get32() { return static_cast<uint32_t>(get64()); }

  [[gnu::noinline]] uint64_t get64() {
    const int32_t index = index_++;
    if (registers_ && index < 8) {
      switch (index) {
        case 0:
          return registers_->r3.u64;
        case 1:
          return registers_->r4.u64;
        case 2:
          return registers_->r5.u64;
        case 3:
          return registers_->r6.u64;
        case 4:
          return registers_->r7.u64;
        case 5:
          return registers_->r8.u64;
        case 6:
          return registers_->r9.u64;
        case 7:
          return registers_->r10.u64;
      }
    }
    return static_cast<u64>(*rex::memory::GuestPtr<rex::be<u64>*>(base_, first_ + 8u * uint32_t(index)));
  }

 protected:
  ArgList(const PPCContext* registers, uint8_t* base, uint32_t first, int32_t index)
      : registers_(registers), base_(base), first_(first), index_(index) {}

 private:
  const PPCContext* registers_;  // null: none
  uint8_t* base_;
  uint32_t first_;  // the guest address where argument 0 would lie
  int32_t index_;
};

//=============================================================================
// StackArgList — reads variadic args from PPC registers/stack
//=============================================================================
// For sprintf, _snprintf, DbgPrint, etc. where varargs follow fixed params.
// Xbox 360 PPC has 64-bit GPRs. Variadic args in r3-r10, then stack at
// r1+0x54 in 8-byte slots (argument 8 is the first of them).
class StackArgList : public ArgList {
 public:
  StackArgList(PPCContext& ctx, uint8_t* base, int32_t start_index)
      : ArgList(&ctx, base, ctx.r1.u32 + 0x54 - 8 * 8, start_index) {}
};

//=============================================================================
// ArrayArgList — reads from guest va_list (8-byte-aligned array in memory)
//=============================================================================
// For vsprintf, _vsnprintf, etc. where a va_list pointer is passed.
// On Xbox 360, va_list is a pointer to an array of 8-byte-aligned values.
class ArrayArgList : public ArgList {
 public:
  ArrayArgList(uint8_t* base, uint32_t arg_ptr) : ArgList(nullptr, base, arg_ptr, 0) {}
};

//=============================================================================
// TextOut — the text, in letters of 8 or 16 bits
//=============================================================================
// Port 1915 (idea 9541): on the stack, and from the heap only when it is longer (it was a std::string, which took a new piece of the heap at 16,
// 31, 61, 121 letters, and a letter at a time).
template <typename Letter>
class TextOut {
 public:
  // Room for `count` letters more, counted as written.
  Letter* add(size_t count) {
    if (count > room_ - size_) [[unlikely]]
      grow(size_ + count);
    Letter* const at = at_ + size_;
    size_ += count;
    return at;
  }
  const Letter* data() const { return at_; }
  size_t size() const { return size_; }

 private:
  [[gnu::cold, gnu::noinline]] void grow(size_t least) {
    const size_t room = std::max(least, room_ * 2);
    std::unique_ptr<Letter[]> larger(new Letter[room]);
    std::memcpy(larger.get(), at_, size_ * sizeof(Letter));
    heap_ = std::move(larger);
    at_ = heap_.get();
    room_ = room;
  }

  static constexpr size_t kOnStack = 512;
  Letter* at_ = here_;
  size_t size_ = 0, room_ = kOnStack;
  std::unique_ptr<Letter[]> heap_;
  Letter here_[kOnStack];  // (not set to 0)
};

//=============================================================================
// FormatData — the format string and where the text goes
//=============================================================================
class FormatData {
 public:
  uint16_t get() {
    const uint16_t result = peek(0);
    if (result) {
      input_ += wide_ ? 2 : 1;
    }
    return result;
  }

  uint16_t peek(int32_t offset) const {
    return wide_ ? rex::byte_swap(reinterpret_cast<const uint16_t*>(input_)[offset]) : uint16_t(input_[offset]);
  }

  void skip(int32_t count) {
    while (count-- > 0) {
      if (!get()) {
        break;
      }
    }
  }

  // Port 1915: the plain text from here on, up to a '%' or the end, as it is: how many letters.
  [[gnu::noinline]] int32_t put_text() {
    int32_t count = 0;
    if (!wide_) {
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC unroll 1  // (a few letters: without these two it is 2 KB)
#pragma GCC novector
#endif
      while (input_[count] != 0 && input_[count] != '%') ++count;
      std::memcpy(narrow_.add(size_t(count)), input_, size_t(count));
      input_ += count;
      return count;
    }
    const uint16_t* const from = reinterpret_cast<const uint16_t*>(input_);
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC unroll 1
#pragma GCC novector
#endif
    while (from[count] != 0 && from[count] != rex::byte_swap(uint16_t('%'))) ++count;
    input_ += 2 * size_t(count);
    if (count_only_) {
      count_ += count;
      return count;
    }
    rex::memory::copy_and_swap(reinterpret_cast<uint16_t*>(wide_out_.add(size_t(count))), from, size_t(count));
    return count;
  }

  bool put(uint16_t c) {
    if (!wide_) {
      if (c >= 0x100) {
        return false;
      }
      *narrow_.add(1) = char(c);
    } else if (!count_only_) {
      *wide_out_.add(1) = char16_t(c);
    } else {
      ++count_;
    }
    return true;
  }

  // `count` times c (< 0x80), and `count` bytes: put for each, all of them fit. Nothing for a count of 0 or below.
  void put_many(char c, int32_t count) {
    if (count <= 0) return;
    if (!wide_)
      std::memset(narrow_.add(size_t(count)), c, size_t(count));
    else
      put_wide(reinterpret_cast<const uint8_t*>(&c), 0, count);
  }
  [[gnu::noinline]] void put_bytes(const uint8_t* bytes, int32_t count) {
    if (count <= 0) return;
    if (!wide_)
      std::memcpy(narrow_.add(size_t(count)), bytes, size_t(count));
    else
      put_wide(bytes, 1, count);
  }

  bool wide() const { return wide_; }

 protected:
  [[gnu::noinline]] void put_wide(const uint8_t* bytes, size_t step, int32_t count) {
    if (count_only_) {
      count_ += count;
      return;
    }
    char16_t* to = wide_out_.add(size_t(count));
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC unroll 1
#pragma GCC novector
#endif
    for (; count > 0; --count, bytes += step) *to++ = char16_t(*bytes);
  }

  FormatData(const void* input, bool wide, bool count_only)
      : input_(static_cast<const uint8_t*>(input)), wide_(wide), count_only_(count_only) {
    if (wide)
      new (&wide_out_) TextOut<char16_t>;
    else
      new (&narrow_) TextOut<char>;
  }
  ~FormatData() {
    if (wide_)
      wide_out_.~TextOut();
    else
      narrow_.~TextOut();
  }
  FormatData(const FormatData&) = delete;  // (the text lies in it)
  FormatData& operator=(const FormatData&) = delete;

  const uint8_t* input_;
  const bool wide_;
  const bool count_only_;
  int32_t count_ = 0;
  union {  // the one that wide_ names
    TextOut<char> narrow_;
    TextOut<char16_t> wide_out_;
  };
};

//=============================================================================
// StringFormatData — narrow char format string I/O
//=============================================================================
class StringFormatData : public FormatData {
 public:
  explicit StringFormatData(const uint8_t* input) : FormatData(input, false, false) {}
  std::string str() const { return std::string(narrow_.data(), narrow_.size()); }
  const char* text() const { return narrow_.data(); }
};

//=============================================================================
// WideStringFormatData — wide (char16_t) format string I/O
//=============================================================================
class WideStringFormatData : public FormatData {
 public:
  explicit WideStringFormatData(const uint16_t* input) : FormatData(input, true, false) {}
  std::u16string wstr() const { return std::u16string(wide_out_.data(), wide_out_.size()); }
  const char16_t* text() const { return wide_out_.data(); }
};

//=============================================================================
// WideCountFormatData — counts wide output without storing
//=============================================================================
class WideCountFormatData : public FormatData {
 public:
  explicit WideCountFormatData(const uint16_t* input) : FormatData(input, true, true) {}
  int32_t count() const { return count_; }
};

//=============================================================================
// format_core — printf format string state machine
//=============================================================================
// Reference: https://msdn.microsoft.com/en-us/library/56e442dc.aspx
[[gnu::cold, gnu::noinline]] inline int32_t format_core(uint8_t* base, FormatData& data, ArgList& args) {
  const bool wide = data.wide();
  int32_t count = 0;

  // Port 1294: the most digits a precision can ask for (Microsoft's C libraries stop at 512 too). The buffer has room for all
  // of them, the 0 that ends them and the leading zero of "%#o"; it was 512 bytes, and digit 512 was written in front of it.
  constexpr int32_t kMaxPrecision = 512;
  char work8[kMaxPrecision + 2];
  char16_t work16[4];
  std::unique_ptr<char[]> number;  // port 1294: the text of a %e / %f / %g / %a that does not fit work8, however long

  struct {
    const void* buffer;
    int32_t length;
    bool is_wide;
    bool swap_wide;
  } text;

  struct {
    char buffer[2];
    int32_t length;
  } prefix;

  auto state = FS_Unknown;
  uint32_t flags = 0;
  int32_t width = 0;
  int32_t precision = -1;
  [[maybe_unused]] ArgumentSize size = AS_Default;
  int32_t radix = 0;
  const char* digits = nullptr;

  text.buffer = nullptr;
  text.is_wide = false;
  text.swap_wide = true;
  text.length = 0;
  prefix.buffer[0] = '\0';
  prefix.length = 0;

  for (uint16_t c;;) {
    if (state == FS_Unknown) count += data.put_text();  // port 1915
    c = data.get();
    if (state == FS_Unknown) {
      if (!c) {  // the end
        return count;
      } else if (c != '%') {
      output:
        if (!data.put(c)) {
          return -1;
        }
        ++count;
        continue;
      }

      state = FS_Start;
      c = data.get();
      // fall through
    }

    // in any state, if c is \0, it's bad
    if (!c) {
      return -1;
    }

  restart:
    switch (state) {
      case FS_Invalid:
      case FS_Unknown:
      case FS_End:
      default: {
        assert_always();
      }

      case FS_Start: {
        if (c == '%') {
          state = FS_Unknown;
          goto output;
        }

        state = FS_Flags;

        // reset to defaults
        flags = 0;
        width = 0;
        precision = -1;
        size = AS_Default;
        radix = 0;
        digits = nullptr;

        text.buffer = nullptr;
        text.is_wide = false;
        text.swap_wide = true;
        text.length = 0;
        prefix.buffer[0] = '\0';
        prefix.length = 0;

        // fall through, don't need to goto restart
      }

      case FS_Flags: {
        if (c == '-') {
          flags |= FF_LeftJustify;
          continue;
        } else if (c == '+') {
          flags |= FF_AddPositive;
          continue;
        } else if (c == '0') {
          flags |= FF_AddLeadingZeros;
          continue;
        } else if (c == ' ') {
          flags |= FF_AddPositiveAsSpace;
          continue;
        } else if (c == '#') {
          flags |= FF_AddPrefix;
          continue;
        }
        state = FS_Width;
        // fall through
      }

      case FS_Width: {
        if (c == '*') {
          width = (int32_t)args.get32();
          if (width < 0) {
            flags |= FF_LeftJustify;
            width = -width;
          }
          state = FS_PrecisionStart;
          continue;
        } else if (c >= '0' && c <= '9') {
          width *= 10;
          width += c - '0';
          continue;
        }
        state = FS_PrecisionStart;
        // fall through
      }

      case FS_PrecisionStart: {
        if (c == '.') {
          state = FS_Precision;
          precision = 0;
          continue;
        }
        state = FS_Size;
        goto restart;
      }

      case FS_Precision: {
        if (c == '*') {
          precision = (int32_t)args.get32();
          if (precision < 0) {
            precision = -1;
          }
          state = FS_Size;
          continue;
        } else if (c >= '0' && c <= '9') {
          precision *= 10;
          precision += c - '0';
          continue;
        }
        state = FS_Size;
        // fall through
      }

      case FS_Size: {
        if (c == 'l') {
          if (data.peek(0) == 'l') {
            data.skip(1);
            flags |= FF_IsLongLong;
          } else {
            flags |= FF_IsLong;
          }
          state = FS_Type;
          continue;
        } else if (c == 'L') {
          state = FS_Type;
          continue;
        } else if (c == 'h') {
          flags |= FF_IsShort;
          state = FS_Type;
          continue;
        } else if (c == 'w') {
          flags |= FF_IsWide;
          state = FS_Type;
          continue;
        } else if (c == 'I') {
          if (data.peek(0) == '6' && data.peek(1) == '4') {
            data.skip(2);
            flags |= FF_IsLongLong;
            state = FS_Type;
            continue;
          } else if (data.peek(0) == '3' && data.peek(1) == '2') {
            data.skip(2);
            state = FS_Type;
            continue;
          } else {
            state = FS_Type;
            continue;
          }
        }
        // fall through
      }

      case FS_Type: {
        switch (c) {
          case 'C': {
            flags |= FF_InvertWide;
            [[fallthrough]];
          }

          case 'c': {
            bool is_wide;
            if (flags & (FF_IsLong | FF_IsWide)) {
              is_wide = true;
            } else if (flags & FF_IsShort) {
              is_wide = false;
            } else {
              is_wide = ((flags & FF_InvertWide) != 0) ^ wide;
            }

            auto value = args.get32();

            if (!is_wide) {
              work8[0] = (uint8_t)value;
              text.buffer = &work8[0];
              text.length = 1;
              text.is_wide = false;
            } else {
              work16[0] = (uint16_t)value;
              text.buffer = &work16[0];
              text.length = 1;
              text.is_wide = true;
              text.swap_wide = false;
            }

            break;
          }

          case 'd':
          case 'i': {
            flags |= FF_IsSigned;
            digits = "0123456789";
            radix = 10;

          integer:
            assert_not_null(digits);
            assert_not_zero(radix);

            int64_t value;

            if (flags & FF_IsLongLong) {
              value = (int64_t)args.get64();
            } else if (flags & FF_IsLong) {
              value = (int32_t)args.get32();
            } else if (flags & FF_IsShort) {
              value = (int16_t)args.get32();
            } else {
              value = (int32_t)args.get32();
            }

            if (precision >= 0) {
              precision = std::min(precision, kMaxPrecision);
            } else {
              precision = 1;
            }

            if ((flags & FF_IsSigned) && value < 0) {
              value = -value;
              flags |= FF_AddNegative;
            }

            if (!(flags & FF_IsLongLong)) {
              value &= UINT32_MAX;
            }

            if (value == 0) {
              prefix.length = 0;
            }

            char* end = &work8[std::size(work8) - 1];
            char* start = end;
            start[0] = '\0';

            if (uint64_t(value) <= UINT32_MAX) {
              start = put_digits(end, uint32_t(value), radix, precision, digits);  // port 1915
              precision = 0;
              value = 0;
            }
            while (precision-- > 0 || value != 0) {
              auto digit = (int32_t)(value % radix);
              value /= radix;
              assert_true(digit < (int32_t)strlen(digits));
              *--start = digits[digit];
            }

            if ((flags & FF_ForceLeadingZero) && (start == end || *start != '0')) {
              *--start = '0';
            }

            text.buffer = start;
            text.length = (int32_t)(end - start);
            text.is_wide = false;
            break;
          }

          case 'o': {
            digits = "01234567";
            radix = 8;
            if (flags & FF_AddPrefix) {
              flags |= FF_ForceLeadingZero;
            }
            goto integer;
          }

          case 'u': {
            digits = "0123456789";
            radix = 10;
            goto integer;
          }

          case 'x':
          case 'X': {
            digits = c == 'x' ? "0123456789abcdef" : "0123456789ABCDEF";
            radix = 16;

            if (flags & FF_AddPrefix) {
              prefix.buffer[0] = '0';
              prefix.buffer[1] = c == 'x' ? 'x' : 'X';
              prefix.length = 2;
            }

            goto integer;
          }

          case 'e':
          case 'E':
          case 'f':
          case 'g':
          case 'G':
          case 'a':
          case 'A': {
            flags |= FF_IsSigned;

            int64_t dummy = args.get64();
            double value;
            std::memcpy(&value, &dummy, sizeof(double));

            if (value < 0) {
              value = -value;
              flags |= FF_AddNegative;
            }

            // Port 1294: it was copied into work8, whatever its length ("%.300f" of 1e300 has 602 letters).
            precision = std::min(precision, kMaxPrecision);
            text.buffer = work8;
            text.length = format_double(work8, sizeof(work8), value, precision, c, flags);
            if (text.length >= int32_t(sizeof(work8))) {
              number.reset(new char[size_t(text.length) + 1]);
              format_double(number.get(), size_t(text.length) + 1, value, precision, c, flags);
              text.buffer = number.get();
            }
            text.is_wide = false;
            break;
          }

          // %n: write character count to guest memory
          case 'n': {
            auto pointer = (uint32_t)args.get32();
            if (flags & FF_IsShort) {
              *rex::memory::GuestPtr<rex::be<u16>*>(base, pointer) = (u16)count;
            } else {
              *rex::memory::GuestPtr<rex::be<u32>*>(base, pointer) = (u32)count;
            }
            state = FS_Unknown;  // port 1294: what follows is text again (its next letter was read as a conversion)
            continue;
          }

          case 'p': {
            digits = "0123456789ABCDEF";
            radix = 16;
            precision = 8;
            flags &= ~(FF_IsLongLong | FF_IsShort);
            flags |= FF_IsLong;
            goto integer;
          }

          case 'S': {
            flags |= FF_InvertWide;
            [[fallthrough]];
          }

          case 's': {
            uint32_t pointer = args.get32();
            int32_t cap = precision < 0 ? INT32_MAX : precision;

            if (pointer == 0) {
              auto nullstr = "(null)";
              text.buffer = nullstr;
              text.length = std::min((int32_t)strlen(nullstr), cap);
              text.is_wide = false;
            } else {
              void* str = rex::memory::GuestPtr<void*>(base, pointer);
              bool is_wide;
              if (flags & (FF_IsLong | FF_IsWide)) {
                is_wide = true;
              } else if (flags & FF_IsShort) {
                is_wide = false;
              } else {
                is_wide = ((flags & FF_InvertWide) != 0) ^ wide;
              }
              int32_t length;

              if (!is_wide) {
                length = 0;
                for (auto s = (const uint8_t*)str; cap > 0 && *s; ++s, cap--) {
                  length++;
                }
              } else {
                length = 0;
                for (auto s = (const uint16_t*)str; cap > 0 && *s; ++s, cap--) {
                  length++;
                }
              }

              text.buffer = str;
              text.length = length;
              text.is_wide = is_wide;
            }
            break;
          }

          // ANSI_STRING / UNICODE_STRING (not implemented)
          case 'Z': {
            assert_always();
            break;
          }

          default: {
            assert_always();
          }
        }
      }
    }

    if (flags & FF_IsSigned) {
      if (flags & FF_AddNegative) {
        prefix.buffer[0] = '-';
        prefix.length = 1;
      } else if (flags & FF_AddPositive) {
        prefix.buffer[0] = '+';
        prefix.length = 1;
      } else if (flags & FF_AddPositiveAsSpace) {
        prefix.buffer[0] = ' ';
        prefix.length = 1;
      }
    }

    int32_t padding = width - text.length - prefix.length;

    if (!(flags & (FF_LeftJustify | FF_AddLeadingZeros)) && padding > 0) {
      count += padding;
      data.put_many(' ', padding);
      padding = -1;  // (as the loop left it: none on the right below)
    }

    if (prefix.length > 0) {
      count += prefix.length;
      data.put_bytes(reinterpret_cast<const uint8_t*>(prefix.buffer), prefix.length);
    }

    if ((flags & FF_AddLeadingZeros) && !(flags & (FF_LeftJustify)) && padding > 0) {
      count += padding;
      data.put_many('0', padding);
      padding = -1;
    }

    int32_t remaining = text.length;
    if (!text.is_wide) {
      data.put_bytes((const uint8_t*)text.buffer, remaining);
    } else {
      auto b = (const uint16_t*)text.buffer;
      while (remaining-- > 0) {
        const uint16_t c16 = *b++;
        if (!data.put(text.swap_wide ? rex::byte_swap(c16) : c16)) {
          return -1;
        }
      }
    }
    count += text.length;

    // right padding
    if ((flags & FF_LeftJustify) && padding > 0) {
      count += padding;
      data.put_many(' ', padding);
    }

    state = FS_Unknown;
  }

  return count;
}

}  // namespace rex::system::format
