#pragma once

// nfsmw-nx (2026-12-02; the 285's xmul, from Deko3D-NFSMW's translator): Xenos products. On the Xbox 360 a product with a
// zero factor is 0 even when the other is Inf or NaN; on the host it is NaN. Each MUL, MAD and DP component is written
// as xmul/xmad (shader_common.h) unless a local proof shows the guard cannot change the result: the same operand twice,
// or literals of the definition table (nonzero and finite). Only identical operand text and literal values count, never
// a constant the game can change, a relative index or a name. RENUT_XENOS_XMUL (CMake XENOS_RECOMP_XMUL) turns it on.
// The 283 guarded every product (GPU 36 -> 52 ms on the console); the 285 skips the proven guards (DKSH 843 -> 592 KB).

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace xenos_product {

struct Operand {
    std::string text;
    bool literal = false;
    uint32_t bits = 0;
};

// "c12.x" -> the literal's bits, from the definition table (ShaderRecompiler::recompileConstants).
using Literals = std::unordered_map<std::string, uint32_t>;

inline Operand Describe(std::string text, const Literals &literals) {
    Operand result{text};
    std::string key = text;
    const bool neg = !key.empty() && key.front() == '-';
    if (neg) key.erase(0, 1);
    const bool absolute = key.size() > 5 && key.substr(0, 4) == "abs(" && key.back() == ')';
    if (absolute) key = key.substr(4, key.size() - 5);
    if (auto it = literals.find(key); it != literals.end()) {
        result.literal = true;
        result.bits = it->second;
        if (absolute) result.bits &= 0x7fffffffu;
        if (neg) result.bits ^= 0x80000000u;
    }
    return result;
}

enum Rule { Guard, Same, Zero, BothNonzero, PositiveProduct, Unit, Finite, Count };
inline constexpr const char *Names[] = {"guard", "same", "zero_literal", "both_nonzero_literals", "finite_sign_proof",
                                        "unit_literal", "finite_literal"};

inline bool NormalFinite(const Operand &a) {
    const uint32_t exponent = a.bits & 0x7f800000u;
    return a.literal && exponent != 0 && exponent != 0x7f800000u;
}

inline Rule Classify(const Operand &a, const Operand &b) {
    // A zero or subnormal literal: Maxwell's FP32 ALU flushes subnormals to zero.
    if ((a.literal && (a.bits & 0x7f800000u) == 0) || (b.literal && (b.bits & 0x7f800000u) == 0)) return Zero;
    if (a.text == b.text) return Same;
    if (NormalFinite(a) && NormalFinite(b)) return BothNonzero;
    // abs(x) * K with K positive (or -abs(x) * K with K negative) always gives +0 when x is 0.
    auto positive = [](const Operand &literal, const Operand &other) {
        if (!NormalFinite(literal)) return false;
        return (literal.bits >> 31) ? other.text.substr(0, 5) == "-abs(" : other.text.substr(0, 4) == "abs(";
    };
    if (positive(a, b) || positive(b, a)) return PositiveProduct;
    if ((a.literal && (a.bits & 0x7fffffffu) == 0x3f800000u) || (b.literal && (b.bits & 0x7fffffffu) == 0x3f800000u))
        return Unit;
    if (NormalFinite(a) || NormalFinite(b)) return Finite;
    return Guard;
}

struct Emitter {
    // Counted per Xenos product component, before the compiler's dead code elimination.
    std::array<uint32_t, Count> mul{}, mad{};

    std::string Product(const Operand &a, const Operand &b, const std::string &c = {}) {
        const Rule rule = Classify(a, b);
        const bool add = !c.empty();
        ++(add ? mad : mul)[rule];
        if (rule == Zero) return add ? "xaddzero(" + c + ")" : "0.0";
        if (rule == Same || rule == BothNonzero || rule == PositiveProduct)
            return add ? "mad(" + a.text + ", " + b.text + ", " + c + ")" : "(" + a.text + " * " + b.text + ")";
        if (rule == Guard) return (add ? "xmad(" : "xmul(") + a.text + ", " + b.text + (add ? ", " + c : "") + ")";
        const bool chooseA = rule == Unit ? (a.literal && (a.bits & 0x7fffffffu) == 0x3f800000u) : NormalFinite(a);
        const auto &literal = chooseA ? a : b;
        const auto &other = chooseA ? b : a;
        // The NaN/Inf guard goes, the -0 normalisation stays. +1/-1 need no multiply at all; any other finite literal
        // keeps a single compare.
        if (!add && rule == Unit)
            return "xaddzero(" + std::string(literal.bits >> 31 ? "-(" : "(") + other.text + "))";
        return (add ? "xmad_finite(" : "xmul_finite(") + other.text + ", " + literal.text + (add ? ", " + c : "") + ")";
    }

    std::string Summary() const {
        std::string s = "\n// XENOS_PRODUCT";
        for (int i = 0; i < Count; ++i)
            s += " " + std::string(Names[i]) + "=" + std::to_string(mul[i]) + "," + std::to_string(mad[i]);
        return s + "\n";
    }
};

}  // namespace xenos_product
