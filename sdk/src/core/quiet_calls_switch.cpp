// renut-ultimate (2026-12-14, game-code ideas 233 and 245; docs/game-code-ideas.md): routines of the generated code that change only
// the registers they name, so that the code around a call keeps everything else where it is.
//
// 233, the text loops' shared halves (rex/ppc/byte_loops.h:
// SkipEqualTextOn, SkipText, SkipEqualBytes) in assembly that uses x0 to x4, x16 and x17 and nothing else. As C++ functions they
// could have changed every caller-saved register, so GCC kept none of a loop's values in one: about twelve were stored before
// each call and loaded after it (Beautiful Katamari's name searches: 38 million calls in ten minutes from one loop alone), and
// the functions around them had to save the callee-saved ones. The wrappers in byte_loops.h tell the compiler these seven.
// The arithmetic is byte_loops.h's, line for line. A group of eight never crosses a 4 KB page (host and guest addresses share
// their low twelve bits: the guest's memory begins on a page).
//
// 245, a store card that has to be cleared (cpu/banjo_hot_card_runs.h, the pch's rex_card_direct_g_): seven instructions at every
// store of the game (lsr, adrp, add, strb, dmb, strb, b), nearly a tenth of the busy functions' code, for what happens some
// thousands of times a second. Here once, with an entry for each register the address may be in (RexQuietCardMark_w0 to _w30, so
// that the site need not move it), and the way back in x17 (the site's adr: the link register stays the function's own, so a
// function without calls stays one). Every other register and the flags come back as they were. The same stores in the same order.
#include <rex/platform.h>

#if REX_PLATFORM_SWITCH && defined(__aarch64__)
#define REX_QUIET_BEGIN(name)                 \
  ".p2align 5\n.globl " name "\n.hidden " name \
  "\n.type " name ", %function\n" name ":\n"
#define REX_QUIET_END(name) ".size " name ", . - " name "\n"
// w3: scratch. To `out` when the eight bytes at `x` are not all on one page.
#define REX_QUIET_PAGE(w, out) "  and w3, " w ", #0xfff\n  cmp w3, #0xff8\n  b.hi " out "\n"
__asm__(
    ".pushsection .text.hot.rex_quiet_text, \"ax\", %progbits\n"
    // x0, x1: two texts. Out x0: how many bytes lie in front of the first that is zero in x0's or differs.
    // Idea 264: the first eight bytes in a straight line (93 % of Beautiful Katamari's compares end there): one test for both
    // pages (an OR of the two offsets below 0xff8 has both below it; the few it stops for nothing go to the loop, which looks
    // at each), then 17 instructions and no branch taken but the return, 21 and one before.
    REX_QUIET_BEGIN("RexQuietSkipEqualText")
    "  orr w3, w0, w1\n"
    "  mov x17, #0x0101010101010101\n"
    "  and w3, w3, #0xff8\n"
    "  cmp w3, #0xff8\n"
    "  b.eq 5f\n"
    "  ldr x3, [x0]\n"
    "  ldr x16, [x1]\n"
    "  sub x4, x3, x17\n"
    "  bic x4, x4, x3\n"
    "  eor x16, x3, x16\n"
    "  and x4, x4, #0x8080808080808080\n"
    "  orr x16, x16, x4\n"
    "  cbz x16, 4f\n"
    "  rbit x16, x16\n"
    "  clz x16, x16\n"
    "  lsr x0, x16, #3\n"
    "  ret\n"
    "4:\n"
    "  mov x2, x0\n"
    "  add x0, x0, #8\n"
    "  add x1, x1, #8\n"
    "  b 1f\n"
    "5:\n"
    "  mov x2, x0\n"
    "1:\n"
    REX_QUIET_PAGE("w0", "3f")
    REX_QUIET_PAGE("w1", "3f")
    "  ldr x3, [x0]\n"
    "  ldr x16, [x1], #8\n"
    "  sub x4, x3, x17\n"
    "  bic x4, x4, x3\n"
    "  eor x3, x3, x16\n"
    "  and x4, x4, #0x8080808080808080\n"
    "  orr x3, x3, x4\n"
    "  cbnz x3, 2f\n"
    "  add x0, x0, #8\n"
    "  b 1b\n"
    "2:\n"
    "  rbit x3, x3\n"
    "  clz x3, x3\n"
    "  add x0, x0, x3, lsr #3\n"
    "3:\n"
    "  sub x0, x0, x2\n"
    "  ret\n"
    REX_QUIET_END("RexQuietSkipEqualText")
    // x0: a text. Out x0: how many bytes lie in front of its zero byte.
    REX_QUIET_BEGIN("RexQuietSkipText")
    "  mov x2, x0\n"
    "  mov x17, #0x0101010101010101\n"
    "1:\n"
    REX_QUIET_PAGE("w0", "3f")
    "  ldr x3, [x0]\n"
    "  sub x4, x3, x17\n"
    "  bic x4, x4, x3\n"
    "  ands x4, x4, #0x8080808080808080\n"
    "  b.ne 2f\n"
    "  add x0, x0, #8\n"
    "  b 1b\n"
    "2:\n"
    "  rbit x4, x4\n"
    "  clz x4, x4\n"
    "  add x0, x0, x4, lsr #3\n"
    "3:\n"
    "  sub x0, x0, x2\n"
    "  ret\n"
    REX_QUIET_END("RexQuietSkipText")
    // x0, x1: two ranges, x2: how many bytes may be skipped. Out x0: how many are equal, at most x2.
    REX_QUIET_BEGIN("RexQuietSkipEqualBytes")
    "  mov x4, x0\n"
    "  add x17, x0, x2\n"
    "1:\n"
    "  cmp x0, x17\n"
    "  b.hs 3f\n"
    REX_QUIET_PAGE("w0", "3f")
    REX_QUIET_PAGE("w1", "3f")
    "  ldr x3, [x0]\n"
    "  ldr x16, [x1], #8\n"
    "  eor x3, x3, x16\n"
    "  cbnz x3, 2f\n"
    "  add x0, x0, #8\n"
    "  b 1b\n"
    "2:\n"
    "  rbit x3, x3\n"
    "  clz x3, x3\n"
    "  add x0, x0, x3, lsr #3\n"
    "3:\n"
    "  cmp x0, x17\n"
    "  csel x0, x0, x17, lo\n"
    "  sub x0, x0, x4\n"
    "  ret\n"
    REX_QUIET_END("RexQuietSkipEqualBytes")
    // wN: a guest address whose page's card is set; back to x17. Card, barrier, group (renut_pch.h's rex_card_direct_g_).
    ".section .text.unlikely.rex_quiet_card, \"ax\", %progbits\n"
    ".p2align 4\n"
    ".irp n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30\n"
    ".globl RexQuietCardMark_w\\n\n"
    ".hidden RexQuietCardMark_w\\n\n"
    ".type RexQuietCardMark_w\\n, %function\n"
    "RexQuietCardMark_w\\n:\n"
    "  stp x0, x1, [sp, #-32]!\n"
    "  mov w0, w\\n\n"
    "  b RexQuietCardMark\n"
    ".size RexQuietCardMark_w\\n, . - RexQuietCardMark_w\\n\n"
    ".endr\n"
    REX_QUIET_BEGIN("RexQuietCardMark")
    "  str x2, [sp, #16]\n"
    "  adrp x1, rex_quiet_base\n"
    "  ldr x1, [x1, #:lo12:rex_quiet_base]\n"
    "  lsr w2, w0, #12\n"
    "  strb wzr, [x1, x2]\n"
    "  adrp x1, rex_card_groups\n"
    "  add x1, x1, #:lo12:rex_card_groups\n"
    "  dmb ishst\n"
    "  lsr w2, w0, #18\n"
    "  strb wzr, [x1, x2]\n"
    "  ldr x2, [sp, #16]\n"
    "  ldp x0, x1, [sp], #32\n"
    "  br x17\n"
    REX_QUIET_END("RexQuietCardMark")
    // Port 1291 (2026-12-27), idea 3501: the same mark, called with bl: one instruction less behind every store than adr x17 and a jump, and
    // a return that the processor's return stack knows. The caller names x30 as changed (one that calls anything has saved it).
    // Port 1541: and x16: in a program with more than 128 MB of code the linker puts a veneer between a `bl` or `b` and these routines that
    // builds its target there. For the same reason no routine called from inline asm takes a value in x16
    // (tools/tests/asm_call_veneer_test.py).
    ".p2align 4\n"
    ".irp n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29\n"
    ".globl RexCardMarkBl_w\\n\n"
    ".hidden RexCardMarkBl_w\\n\n"
    ".type RexCardMarkBl_w\\n, %function\n"
    "RexCardMarkBl_w\\n:\n"
    "  stp x0, x1, [sp, #-32]!\n"
    "  mov w0, w\\n\n"
    "  b RexCardMarkBl\n"
    ".size RexCardMarkBl_w\\n, . - RexCardMarkBl_w\\n\n"
    ".endr\n"
    REX_QUIET_BEGIN("RexCardMarkBl")
    "  str x2, [sp, #16]\n"
    "  adrp x1, rex_quiet_base\n"
    "  ldr x1, [x1, #:lo12:rex_quiet_base]\n"
    "  lsr w2, w0, #12\n"
    "  strb wzr, [x1, x2]\n"
    "  adrp x1, rex_card_groups\n"
    "  add x1, x1, #:lo12:rex_card_groups\n"
    "  dmb ishst\n"
    "  lsr w2, w0, #18\n"
    "  strb wzr, [x1, x2]\n"
    "  ldr x2, [sp, #16]\n"
    "  ldp x0, x1, [sp], #32\n"
    "  ret\n"
    REX_QUIET_END("RexCardMarkBl")
    // Port 1862 (2026-12-28), idea 5955: a denormal single's double, for rex::ppc::SingleToDoublePure (rex/ppc/diet_ops.h; batch 9's idea 1112 has the
    // same routine for the generated code): the bits in a word at sp, not in x16 (a veneer builds its target there); back in x17 with the
    // double's bits in x16 and the word gone. Every other register and the flags as they were.
    ".section .text.rex_quiet_denormal, \"ax\", %progbits\n"
    REX_QUIET_BEGIN("RexQuietDenormal")
    "  stp x0, x1, [sp, #-16]!\n"
    "  ldr w16, [sp, #16]\n"
    "  and w0, w16, #0x7fffff\n"
    "  clz w1, w0\n"
    "  sub w1, w1, #8\n"
    "  lsl w0, w0, w1\n"
    "  and x0, x0, #0x7fffff\n"
    "  lsl x0, x0, #29\n"
    "  neg w1, w1\n"
    "  add w1, w1, #897\n"
    "  orr x0, x0, x1, lsl #52\n"
    "  lsr w16, w16, #31\n"
    "  orr x16, x0, x16, lsl #63\n"
    "  ldp x0, x1, [sp], #32\n"
    "  br x17\n"
    REX_QUIET_END("RexQuietDenormal")
    // Port 1291, idea 3507: rex::memory::MarkStoreCardsAt for the pages w1 to w2 (x0: the cards); every register but x16, x17 kept.
    ".section .text.hot.rex_quiet_natives, \"ax\", %progbits\n"
    REX_QUIET_BEGIN("RexQuietCardRange")
    "  stp x3, x4, [sp, #-16]!\n"
    "  mov w3, w1\n"
    "  mov w4, #0\n"
    "1:\n"
    "  ldrb w16, [x0, x3]\n"
    "  cbz w16, 2f\n"
    "  strb wzr, [x0, x3]\n"
    "  mov w4, #1\n"
    "2:\n"
    "  add w3, w3, #1\n"
    "  cmp w3, w2\n"
    "  b.ls 1b\n"
    "  cbz w4, 4f\n"
    "  adrp x16, rex_card_groups\n"
    "  add x16, x16, :lo12:rex_card_groups\n"
    "  lsr w3, w1, #6\n"
    "  lsr w4, w2, #6\n"
    "  dmb ishst\n"
    "3:\n"
    "  strb wzr, [x16, x3]\n"
    "  add w3, w3, #1\n"
    "  cmp w3, w4\n"
    "  b.ls 3b\n"
    "4:\n"
    "  ldp x3, x4, [sp], #16\n"
    "  ret\n"
    REX_QUIET_END("RexQuietCardRange")
    // Port 1291, idea 3500: x2 bytes from x1 to x0, upwards, every load in front of the stores behind it (x0-x2, v30, v31 changed); and
    // x2 bytes at x0 filled with w1's low byte (x0, x2, v30 changed).
    REX_QUIET_BEGIN("RexQuietCopy")
    "  subs x2, x2, #32\n"
    "  b.lo 2f\n"
    "1:\n"
    "  ldp q30, q31, [x1], #32\n"
    "  subs x2, x2, #32\n"
    "  stp q30, q31, [x0], #32\n"
    "  b.hs 1b\n"
    "2:\n"
    "  tbz w2, #4, 3f\n"
    "  ldr q30, [x1], #16\n"
    "  str q30, [x0], #16\n"
    "3:\n"
    "  tbz w2, #3, 4f\n"
    "  ldr d30, [x1], #8\n"
    "  str d30, [x0], #8\n"
    "4:\n"
    "  tbz w2, #2, 5f\n"
    "  ldr s30, [x1], #4\n"
    "  str s30, [x0], #4\n"
    "5:\n"
    "  tbz w2, #1, 6f\n"
    "  ldr h30, [x1], #2\n"
    "  str h30, [x0], #2\n"
    "6:\n"
    "  tbz w2, #0, 7f\n"
    "  ldr b30, [x1]\n"
    "  str b30, [x0]\n"
    "7:\n"
    "  ret\n"
    REX_QUIET_END("RexQuietCopy")
    REX_QUIET_BEGIN("RexQuietFill")
    "  dup v30.16b, w1\n"
    "  subs x2, x2, #32\n"
    "  b.lo 2f\n"
    "1:\n"
    "  subs x2, x2, #32\n"
    "  stp q30, q30, [x0], #32\n"
    "  b.hs 1b\n"
    "2:\n"
    "  tbz w2, #4, 3f\n"
    "  str q30, [x0], #16\n"
    "3:\n"
    "  tbz w2, #3, 4f\n"
    "  str d30, [x0], #8\n"
    "4:\n"
    "  tbz w2, #2, 5f\n"
    "  str s30, [x0], #4\n"
    "5:\n"
    "  tbz w2, #1, 6f\n"
    "  str h30, [x0], #2\n"
    "6:\n"
    "  tbz w2, #0, 7f\n"
    "  str b30, [x0]\n"
    "7:\n"
    "  ret\n"
    REX_QUIET_END("RexQuietFill")
    ".popsection\n");

// The guest's memory (rex::memory::Memory::Initialize sets it before any guest code runs).
extern "C" [[gnu::visibility("hidden")]] unsigned char* rex_quiet_base;
unsigned char* rex_quiet_base = nullptr;
#endif
