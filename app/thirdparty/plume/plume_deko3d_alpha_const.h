// Port 1212 (fh1-nx, KazekiKitten, its "Early Z for the cars"; 2026-12-26): a pixel shader whose alpha test compares one
// value that is the same for every pixel of a draw: a float constant of the shader's, or a number. The draw can then say
// before it draws whether the test passes, and one that passes needs no test: no discard in the shader, and depth tested
// before it. Read from the shader's own text (tools/deko3d_glsl_opt.py, pass alphamask, writes the call); pure, so
// tools/tests/alpha_const_test.cpp runs it on the PC.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace plume {

    // What the alpha test compares: nothing usable, component 'component' of pixel float constant 'reg', or 'value'.
    struct Deko3DAlphaSource {
        enum Kind : uint8_t { None, Constant, Value } kind = None;
        uint8_t component = 0;
        uint16_t reg = 0;
        float value = 0.0f;
    };

    // The one operand of every dk_alpha_pass call of the text, when it is "g_UboPixel.v[N].c" (N below 256) or a decimal
    // number; None for anything else (a register, an expression), for no call, and for calls that differ.
    inline Deko3DAlphaSource ParseDeko3DAlphaSource(std::string_view text) {
        constexpr std::string_view call = "dk_alpha_pass(g_UboShared.v[34u].w, ";
        constexpr std::string_view constant = "g_UboPixel.v[";
        std::string_view operand;
        for (size_t at = text.find(call); at != std::string_view::npos; at = text.find(call, at)) {
            at += call.size();
            // The operand ends at the comma before the reference; a bracket or a space in it is an expression.
            const size_t end = text.find_first_of(", ()\n", at);
            if (end == std::string_view::npos || text[end] != ',' || end == at)
                return {};
            const std::string_view here = text.substr(at, end - at);
            if (!operand.empty() && here != operand)
                return {};
            operand = here;
        }
        Deko3DAlphaSource out;
        if (operand.empty())
            return out;
        if (operand.substr(0, constant.size()) == constant) {
            size_t at = constant.size();
            uint32_t reg = 0;
            size_t digits = 0;
            for (; at < operand.size() && operand[at] >= '0' && operand[at] <= '9' && digits < 4; ++at, ++digits)
                reg = reg * 10 + uint32_t(operand[at] - '0');
            if (at < operand.size() && operand[at] == 'u')
                ++at;
            if (!digits || reg > 255 || operand.size() != at + 3 || operand[at] != ']' || operand[at + 1] != '.')
                return out;
            const size_t component = std::string_view("xyzw").find(operand[at + 2]);
            if (component == std::string_view::npos)
                return out;
            out.kind = Deko3DAlphaSource::Constant;
            out.reg = uint16_t(reg);
            out.component = uint8_t(component);
            return out;
        }
        // A number as SPIRV-Cross writes one: digits with a point, a sign and an exponent allowed. Not hexadecimal, not a name.
        if (operand.find_first_not_of("0123456789.eE+-") != std::string_view::npos ||
            operand.find('.') == std::string_view::npos || operand.find_first_of("0123456789") == std::string_view::npos)
            return out;
        const std::string number(operand);
        char *end = nullptr;
        const float value = std::strtof(number.c_str(), &end);
        if (!end || *end)
            return out;
        out.kind = Deko3DAlphaSource::Value;
        out.value = value;
        return out;
    }

    // Whether D3D compare function 'func' (less 1, equal 2, greater 4; 0-7) lets alpha 'a' pass against reference 'r'
    // wherever the shader's dk_alpha_pass would. False when that cannot be said for certain: a NaN or an infinity (a
    // constant with every exponent bit set can reach the GPU as 0, banjo_renut_const_nan_flush) or a denormal (the GPU's
    // compares take it for 0).
    inline bool Deko3DAlphaPasses(uint32_t func, float a, float r) {
        const auto plain = [](float v) { return std::isnormal(v) || v == 0.0f; };
        if (!plain(a) || !plain(r))
            return false;
        return ((func & 1u) && a < r) || ((func & 2u) && a == r) || ((func & 4u) && a > r);
    }

}  // namespace plume
