/**
 * Port 1005 (Transformers3DOTM-NX, mzy1996, 2026-12-26; its six fixed shapes written as one small decoder): thunks the code
 * generator missed, read from the guest's own code when they are first called.
 *
 * The linker and the compiler put short functions that only a virtual table names between the others: a `this` moved and a
 * branch, a member's own virtual call, an empty method. The generator finds functions by calls and by .pdata, which a leaf
 * without a frame has no entry in, so such an address had no function and calling it stopped the game. DecodeGuestThunk reads
 * the instructions there and answers only for a run of at most kMostInstructions straight-line ones that ends in blr, b or
 * bctr and
 *   - loads words, adds constants, moves registers, makes a bool of a word (addic, subfe), sets ctr: nothing is stored;
 *   - reads no register but the arguments r3-r10 and what the run itself has written (the caller may keep others in locals);
 *   - writes no register but the volatile ones (r0, r3-r12, ctr, the carry).
 * Anything else is no thunk and stops as before. Each instruction does what the generated code for it does
 * (src/codegen/builders). No kernel here: tools/tests/guest_thunk_test.cpp.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace rex::system {

struct GuestThunk {
  static constexpr size_t kMostInstructions = 12;
  enum class Op : uint8_t { kNothing, kLoadWord, kAdd, kMove, kAddCarrying, kSubtractExtended, kReturn, kJump, kJumpCtr };
  struct Step {
    Op op = Op::kNothing;
    uint8_t to = 0, a = 0, b = 0;  // registers; a = 0 of kAdd: the constant alone
    int32_t value = 0;             // the constant; kJump: the target
  };
  Step steps[kMostInstructions];
  uint32_t words[kMostInstructions] = {};  // the instructions, to see that the code is still the same
  uint8_t count = 0;
};

// `address`: the called address, `code_end` the end of its module's code. `read` takes a guest address inside the code and
// gives the instruction word. False: not a thunk (the reason to stop).
template <typename Read>
bool DecodeGuestThunk(uint32_t address, uint32_t code_begin, uint32_t code_end, Read read, GuestThunk* out) {
  using Op = GuestThunk::Op;
  if ((address & 3u) || address < code_begin || address >= code_end) return false;
  uint32_t known = 0x7F8u;  // r3-r10: the registers whose value is certain
  constexpr uint32_t kVolatile = 0x1FF9u;  // r0, r3-r12: those a function may change
  bool ctr = false, carry = false;
  GuestThunk t;
  for (size_t i = 0; i < GuestThunk::kMostInstructions; ++i) {
    const uint32_t at = address + uint32_t(i) * 4;
    if (at >= code_end || code_end - at < 4) return false;
    const uint32_t w = read(at);
    GuestThunk::Step& s = t.steps[i];
    t.words[i] = w;
    t.count = uint8_t(i + 1);
    const uint32_t primary = w >> 26, d = (w >> 21) & 31u, a = (w >> 16) & 31u, b = (w >> 11) & 31u;
    const int32_t constant = int32_t(int16_t(uint16_t(w)));  // sign-extended (the peer's took a displacement as unsigned)
    auto reads = [&](uint32_t r) { return ((known >> r) & 1u) != 0; };
    auto writes = [&](uint32_t r) {
      if (!((kVolatile >> r) & 1u)) return false;
      known |= 1u << r;
      s.to = uint8_t(r);
      return true;
    };
    if (w == 0x4E800020u) {  // blr
      s.op = Op::kReturn;
      *out = t;
      return true;
    }
    if (w == 0x4E800420u) {  // bctr
      if (!ctr) return false;
      s.op = Op::kJumpCtr;
      *out = t;
      return true;
    }
    if (primary == 18) {  // b: relative, no link, to somewhere else in the code
      if (w & 3u) return false;
      int32_t offset = int32_t(w & 0x03FFFFFCu);
      if (offset & 0x02000000) offset -= 0x04000000;
      const uint32_t target = at + uint32_t(offset);
      if (target < code_begin || target >= code_end || (target >= address && target <= at)) return false;
      s.op = Op::kJump;
      s.value = int32_t(target);
      *out = t;
      return true;
    }
    if (w == 0x60000000u) continue;  // nop
    if (primary == 32) {             // lwz rD, d(rA)
      if (a == 0 || !reads(a) || !writes(d)) return false;
      s.op = Op::kLoadWord, s.a = uint8_t(a), s.value = constant;
    } else if (primary == 14 || primary == 15) {  // addi, addis (li, lis)
      if ((a != 0 && !reads(a)) || !writes(d)) return false;
      s.op = Op::kAdd, s.a = uint8_t(a), s.value = primary == 14 ? constant : int32_t(uint32_t(constant) << 16);
    } else if (primary == 12) {  // addic rD, rA, value
      if (!reads(a) || !writes(d)) return false;
      s.op = Op::kAddCarrying, s.a = uint8_t(a), s.value = constant;
      carry = true;
    } else if (primary == 31 && (w & 0x7FFu) == (444u << 1)) {  // mr rA, rS (or rA,rS,rS)
      if (d != b || !reads(d) || !writes(a)) return false;
      s.op = Op::kMove, s.a = uint8_t(d);
    } else if (primary == 31 && (w & 0x7FFu) == (136u << 1)) {  // subfe rD, rA, rB
      if (!carry || !reads(a) || !reads(b) || !writes(d)) return false;
      s.op = Op::kSubtractExtended, s.a = uint8_t(a), s.b = uint8_t(b);
    } else if ((w & 0xFC1FFFFFu) == 0x7C0903A6u) {  // mtctr rS
      if (!reads(d)) return false;
      s.op = Op::kMove, s.a = uint8_t(d), s.to = 32;
      ctr = true;
    } else {
      return false;
    }
  }
  return false;
}

// Runs one. `reg(i)` gives a reference to the 64-bit register i (0, 3-12; 32: ctr), `load` a guest address's word in the
// host's order. True: go on at *next (the caller's tail call; 0 there is the game's own call of a null pointer). False: it
// returned.
template <typename Register, typename Load>
bool RunGuestThunk(const GuestThunk& t, Register reg, Load load, uint32_t* next) {
  using Op = GuestThunk::Op;
  uint64_t carry = 0;
  for (size_t i = 0; i < t.count; ++i) {
    const GuestThunk::Step& s = t.steps[i];
    switch (s.op) {
      case Op::kNothing:
        break;
      case Op::kLoadWord:
        reg(s.to) = load(uint32_t(reg(s.a)) + uint32_t(s.value));
        break;
      case Op::kAdd:
        reg(s.to) = (s.a ? reg(s.a) : 0) + uint64_t(int64_t(s.value));
        break;
      case Op::kMove:
        reg(s.to) = reg(s.a);
        break;
      case Op::kAddCarrying: {
        const uint64_t from = reg(s.a);
        carry = uint32_t(from) > ~uint32_t(s.value) ? 1 : 0;
        reg(s.to) = from + uint64_t(int64_t(s.value));
        break;
      }
      case Op::kSubtractExtended: {
        const uint64_t a = ~reg(s.a), b = reg(s.b);
        const uint64_t low = uint64_t(uint32_t(a)) + uint32_t(b) + carry;
        reg(s.to) = a + b + carry;
        carry = low >> 32;
        break;
      }
      case Op::kReturn:
        return false;
      case Op::kJump:
        *next = uint32_t(s.value);
        return true;
      case Op::kJumpCtr:
        *next = uint32_t(reg(32)) & ~3u;
        return true;
    }
  }
  return false;
}

}  // namespace rex::system
