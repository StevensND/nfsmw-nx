// Game-code idea 267 (rex/ppc/fixed_ctx.h): from here to fixed_ctx_off.h `ctx` is the guest registers in x27, and the functions' own first
// argument has another name. Included by the generated code (tools/fixed_ctx.py), again and again: no #pragma once.
#include <rex/ppc/fixed_ctx.h>
#if defined(REX_FIXED_CTX)
#undef REX_CTX_NAME
#define REX_CTX_NAME rex_ctx_arg
#define ctx (*rex_ctx_reg)
#if defined(RENUT_FIXED_CTX_CHECK)
#undef REX_FUNC_PROLOGUE
#define REX_FUNC_PROLOGUE() REX_CTX_CHECK(REX_CTX_NAME)
#endif
#endif
