// Copyright 2026 StevensND / nfsmw-nx contributors, Bánh Mì
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Port 1120 (nfsmw-nx's DXBC converter, as spacemarine-nx, evil_within-nx and dmc_devil-nx carry it, 2026-12-26): LSFG's
// compute shaders of a Lossless.dll that holds them as DXBC only (3.3.0 and later), rewritten as SPIR-V. A C++ port of its
// authors' lsfg_dxbc.js. The base's changes: a DLL that has SPIR-V is not copied (kHasSpirv); everything a file can say is
// checked before it is used as an index or a size (operand counts, register numbers, the resource tree's walk, a second
// "else", an "if" left open), so that a file of another version is refused, never read past its end.
#include "lsfg_dxbc.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>
#include <utility>

namespace lsfg_dxbc {
namespace {

constexpr std::uint32_t kRcData = 10;
constexpr std::uint32_t kShaderCount = 48;
constexpr std::uint32_t kUsualFirstId = 255;
constexpr std::uint32_t kSpirvMagic = 0x07230203u;
constexpr std::uint32_t kDxbcMagic = 0x43425844u;
constexpr std::uint32_t kPeMagic = 0x00004550u;
constexpr std::uint32_t kMaxResourceEntries = 65536;
constexpr std::uint32_t kMaxBindings = 16;      // of a kind: the SPIR-V's binding numbers are 16 apart
constexpr std::uint32_t kMaxCBufferVec4 = 4096;  // D3D11's constant buffer
constexpr std::uint32_t kMaxTgsmWords = 8192;    // D3D11's 32 KiB of thread group memory

struct ShaderSpec {
    const char* signature;
    std::uint32_t format;  // SPIR-V ImageFormat; 0 = none declared
};

constexpr std::array<ShaderSpec, kShaderCount> kShaders{{
    {"1 1 7 32 32 1", 15}, {"5 2 1 16 16 1", 0},  {"9 2 3 8 8 1", 4},   {"10 2 2 8 8 1", 4},
    {"3 1 4 8 8 1", 4},    {"4 1 4 8 8 1", 4},    {"4 1 4 8 8 1", 4},   {"6 2 1 8 8 1", 2},
    {"3 1 4 8 8 1", 4},    {"4 1 4 8 8 1", 4},    {"4 1 4 8 8 1", 4},   {"6 2 1 8 8 1", 2},
    {"1 1 2 8 8 1", 4},    {"2 1 2 8 8 1", 4},    {"2 1 4 8 8 1", 4},   {"4 1 4 8 8 1", 4},
    {"2 1 2 8 8 1", 4},    {"2 1 2 8 8 1", 4},    {"2 1 2 8 8 1", 4},   {"3 2 1 8 8 1", 2},
    {"12 1 2 8 8 1", 4},   {"2 1 2 8 8 1", 4},    {"2 1 2 8 8 1", 4},   {"2 1 2 8 8 1", 4},
    {"2 1 6 32 32 1", 15}, {"5 2 3 8 8 1", 4},    {"6 2 1 8 8 1", 4},   {"3 1 2 8 8 1", 4},
    {"2 1 2 8 8 1", 4},    {"2 1 2 8 8 1", 4},    {"4 2 1 8 8 1", 2},   {"3 1 2 8 8 1", 4},
    {"2 1 2 8 8 1", 4},    {"2 1 2 8 8 1", 4},    {"4 2 1 8 8 1", 2},   {"1 1 1 8 8 1", 4},
    {"1 1 1 8 8 1", 4},    {"1 1 2 8 8 1", 4},    {"2 1 2 8 8 1", 4},   {"1 1 1 8 8 1", 4},
    {"1 1 1 8 8 1", 4},    {"1 1 1 8 8 1", 4},    {"2 2 1 8 8 1", 2},   {"6 1 2 8 8 1", 4},
    {"2 1 2 8 8 1", 4},    {"2 1 2 8 8 1", 4},    {"2 1 2 8 8 1", 4},   {"2 1 6 32 32 1", 15},
}};

inline std::uint16_t read_u16(std::span<const std::uint8_t> b, std::size_t off) noexcept {
    if (off + 2 > b.size()) return 0;
    std::uint16_t v = 0;
    std::memcpy(&v, b.data() + off, 2);
    return v;
}

inline std::uint32_t read_u32(std::span<const std::uint8_t> b, std::size_t off) noexcept {
    if (off + 4 > b.size()) return 0;
    std::uint32_t v = 0;
    std::memcpy(&v, b.data() + off, 4);
    return v;
}

inline void write_u16(std::vector<std::uint8_t>& b, std::size_t off, std::uint16_t v) noexcept {
    std::memcpy(b.data() + off, &v, 2);
}

inline void write_u32(std::vector<std::uint8_t>& b, std::size_t off, std::uint32_t v) noexcept {
    std::memcpy(b.data() + off, &v, 4);
}

inline std::uint32_t magic_of(std::span<const std::uint8_t> bytes) noexcept {
    return bytes.size() < 4 ? 0u : read_u32(bytes, 0);
}

inline bool set_err(std::string& err, const std::string& msg) {
    err = msg;
    return false;
}

// --- PE resource reader ------------------------------------------------------
bool read_resources(std::span<const std::uint8_t> dll,
                    std::map<std::uint32_t, std::span<const std::uint8_t>>& out,
                    std::string& err) {
    out.clear();
    if (dll.size() < 0x40) return set_err(err, "not a PE file");
    const std::uint32_t pe = read_u32(dll, 0x3c);
    if (static_cast<std::size_t>(pe) + 24 > dll.size() || read_u32(dll, pe) != kPeMagic) {
        return set_err(err, "not a PE file");
    }
    const std::uint16_t sections = read_u16(dll, pe + 6);
    const std::size_t optional = pe + 24;
    if (optional + 2 > dll.size()) return set_err(err, "truncated PE optional header");
    const std::size_t directories = optional + (read_u16(dll, optional) == 0x20b ? 112 : 96);
    if (directories + 20 > dll.size()) return set_err(err, "truncated PE data directories");
    const std::uint32_t root = read_u32(dll, directories + 16);
    const std::size_t table = optional + read_u16(dll, pe + 20);
    if (table + static_cast<std::size_t>(sections) * 40 > dll.size()) {
        return set_err(err, "truncated PE section table");
    }

    auto offset_of = [&](std::uint32_t rva, std::uint32_t& off) -> bool {
        for (std::uint16_t i = 0; i < sections; ++i) {
            const std::size_t s = table + 40u * i;
            const std::uint32_t start = read_u32(dll, s + 12);
            const std::uint32_t vsz = read_u32(dll, s + 8);
            const std::uint32_t rsz = read_u32(dll, s + 16);
            const std::uint32_t span = std::max(vsz, rsz);
            if (rva >= start && rva - start < span) {
                const std::uint64_t at = std::uint64_t(rva - start) + read_u32(dll, s + 20);
                off = static_cast<std::uint32_t>(at);
                return at <= dll.size() && at <= 0xffffffffu;
            }
        }
        return false;
    };

    std::uint32_t base = 0;
    if (!root || !offset_of(root, base)) return set_err(err, "resource outside the file");

    std::vector<std::uint32_t> path;
    std::uint32_t visited = 0;  // a tree whose branches lead back into it ends here
    auto walk = [&](auto&& self, std::uint32_t at) -> bool {
        if (static_cast<std::size_t>(at) + 16 > dll.size()) return set_err(err, "resource outside the file");
        const std::uint32_t entries = read_u16(dll, at + 12) + read_u16(dll, at + 14);
        for (std::uint32_t i = 0; i < entries; ++i) {
            if (++visited > kMaxResourceEntries) return set_err(err, "too many resources");
            const std::size_t e = static_cast<std::size_t>(at) + 16 + 8u * i;
            if (e + 8 > dll.size()) return set_err(err, "resource outside the file");
            const std::uint32_t id = read_u32(dll, e);
            const std::uint32_t child = read_u32(dll, e + 4);
            if (child & 0x80000000u) {
                if (path.size() < 3) {
                    path.push_back(id);
                    if (!self(self, base + (child & 0x7fffffffu))) return false;
                    path.pop_back();
                }
            } else if (path.size() >= 2 && path[0] == kRcData) {
                const std::size_t de = static_cast<std::size_t>(base) + child;
                if (de + 8 > dll.size()) return set_err(err, "resource outside the file");
                std::uint32_t data_off = 0;
                const std::uint32_t data_rva = read_u32(dll, de);
                const std::uint32_t data_sz = read_u32(dll, de + 4);
                if (!offset_of(data_rva, data_off) || static_cast<std::size_t>(data_off) + data_sz > dll.size()) {
                    return set_err(err, "resource outside the file");
                }
                out[path[1]] = dll.subspan(data_off, data_sz);
            }
        }
        return true;
    };
    return walk(walk, base);
}

// --- DXBC parser -------------------------------------------------------------
enum OpCode : std::uint32_t {
    OP_ADD = 0, OP_AND = 1, OP_DIV = 14, OP_DP3 = 16, OP_DP4 = 17, OP_ELSE = 18,
    OP_ENDIF = 21, OP_EXP = 25, OP_GE = 29, OP_IADD = 30, OP_IF = 31, OP_IEQ = 32,
    OP_IMAD = 35, OP_IMUL = 38, OP_INE = 39, OP_ISHL = 41, OP_ITOF = 43, OP_LOG = 47,
    OP_MAD = 50, OP_MIN = 51, OP_MAX = 52, OP_MOV = 54, OP_MOVC = 55, OP_MUL = 56,
    OP_RESINFO = 61, OP_RET = 62, OP_SAMPLE_L = 72, OP_UDIV = 78, OP_USHR = 85,
    OP_UTOF = 86, OP_DCL_RESOURCE = 88, OP_DCL_CONSTANT_BUFFER = 89,
    OP_DCL_SAMPLER = 90, OP_DCL_INPUT = 95, OP_DCL_TEMPS = 104,
    OP_DCL_GLOBAL_FLAGS = 106, OP_DCL_THREAD_GROUP = 155, OP_DCL_UAV_TYPED = 156,
    OP_DCL_TGSM_STRUCTURED = 160, OP_STORE_UAV_TYPED = 164,
    OP_LD_STRUCTURED = 167, OP_STORE_STRUCTURED = 168, OP_SYNC = 190,
};

constexpr std::uint32_t kTemp = 0;
constexpr std::uint32_t kImm32 = 4;
constexpr std::uint32_t kSampler = 6;
constexpr std::uint32_t kResource = 7;
constexpr std::uint32_t kCBuffer = 8;
constexpr std::uint32_t kNull = 13;
constexpr std::uint32_t kUav = 30;
constexpr std::uint32_t kTgsm = 31;
constexpr std::uint32_t kThread = 32;
constexpr std::uint32_t kLocal = 34;

struct Operand {
    std::uint32_t type = 0;
    std::uint32_t mask = 0;
    std::array<std::uint32_t, 4> swizzle{0, 0, 0, 0};
    bool negate = false;
    bool abs = false;
    std::vector<std::uint32_t> index;
    std::array<std::uint32_t, 4> values{0, 0, 0, 0};
};

struct Instruction {
    std::uint32_t code = 0;
    std::uint32_t control = 0;
    std::vector<Operand> operands;
    std::array<std::int32_t, 2> offset{0, 0};
};

struct ParsedShader {
    std::vector<Instruction> instructions;
    std::uint32_t textures = 0;
    std::uint32_t samplers = 0;
    std::uint32_t uavs = 0;
    std::uint32_t cbuffer = 0;
    bool has_tgsm = false;
    std::uint32_t tgsm_stride = 0;
    std::uint32_t tgsm_count = 0;
    std::array<std::uint32_t, 3> group{1, 1, 1};
    std::map<std::string, std::string> names;
};

bool is_known_op(std::uint32_t code) noexcept {
    switch (code) {
    case OP_ADD: case OP_AND: case OP_DIV: case OP_DP3: case OP_DP4: case OP_ELSE:
    case OP_ENDIF: case OP_EXP: case OP_GE: case OP_IADD: case OP_IF: case OP_IEQ:
    case OP_IMAD: case OP_IMUL: case OP_INE: case OP_ISHL: case OP_ITOF: case OP_LOG:
    case OP_MAD: case OP_MIN: case OP_MAX: case OP_MOV: case OP_MOVC: case OP_MUL:
    case OP_RESINFO: case OP_RET: case OP_SAMPLE_L: case OP_UDIV: case OP_USHR:
    case OP_UTOF: case OP_DCL_RESOURCE: case OP_DCL_CONSTANT_BUFFER:
    case OP_DCL_SAMPLER: case OP_DCL_INPUT: case OP_DCL_TEMPS:
    case OP_DCL_GLOBAL_FLAGS: case OP_DCL_THREAD_GROUP: case OP_DCL_UAV_TYPED:
    case OP_DCL_TGSM_STRUCTURED: case OP_STORE_UAV_TYPED:
    case OP_LD_STRUCTURED: case OP_STORE_STRUCTURED: case OP_SYNC:
        return true;
    default:
        return false;
    }
}

// The operands to_spirv reads of an instruction.
std::size_t operands_of(std::uint32_t code) noexcept {
    switch (code) {
    case OP_IF: return 1;
    case OP_MOV: case OP_EXP: case OP_LOG: case OP_ITOF: case OP_UTOF: return 2;
    case OP_ADD: case OP_MUL: case OP_DIV: case OP_MIN: case OP_MAX: case OP_DP3: case OP_DP4: case OP_GE:
    case OP_IEQ: case OP_INE: case OP_IADD: case OP_AND: case OP_ISHL: case OP_USHR: case OP_RESINFO:
    case OP_STORE_UAV_TYPED: return 3;
    case OP_MOVC: case OP_MAD: case OP_IMUL: case OP_IMAD: case OP_UDIV: case OP_LD_STRUCTURED:
    case OP_STORE_STRUCTURED: return 4;
    case OP_SAMPLE_L: return 5;
    default: return 0;
    }
}

bool is_dcl_op(std::uint32_t code) noexcept {
    switch (code) {
    case OP_DCL_RESOURCE: case OP_DCL_CONSTANT_BUFFER: case OP_DCL_SAMPLER:
    case OP_DCL_INPUT: case OP_DCL_TEMPS: case OP_DCL_GLOBAL_FLAGS:
    case OP_DCL_THREAD_GROUP: case OP_DCL_UAV_TYPED: case OP_DCL_TGSM_STRUCTURED:
        return true;
    default:
        return false;
    }
}

bool read_operand(const std::vector<std::uint32_t>& t, std::size_t& at, Operand& op, std::string& err) {
    if (at >= t.size()) return set_err(err, "truncated operand");
    const std::uint32_t token = t[at++];
    op = Operand{};
    op.type = (token >> 12) & 0xffu;
    const std::uint32_t components = token & 3u;
    const std::uint32_t bits = (token >> 4) & 0xffu;
    if (components == 2u) {
        switch ((token >> 2) & 3u) {
        case 0:
            op.mask = bits & 15u;
            op.swizzle = {0, 1, 2, 3};
            break;
        case 1:
            for (std::uint32_t i = 0; i < 4; ++i) op.swizzle[i] = (bits >> (2u * i)) & 3u;
            break;
        default:
            op.swizzle.fill(bits & 3u);
            break;
        }
    }
    std::uint32_t more = token >> 31;
    while (more) {
        if (at >= t.size()) return set_err(err, "truncated operand extension");
        const std::uint32_t ext = t[at++];
        more = ext >> 31;
        if ((ext & 0x3fu) == 1u) {
            op.negate = ((ext >> 6) & 1u) != 0;
            op.abs = ((ext >> 6) & 2u) != 0;
        }
    }
    if (op.type == kImm32) {
        const std::size_t n = (components == 1u) ? 1u : 4u;
        if (at + n > t.size()) return set_err(err, "truncated imm32");
        if (components == 1u) {
            op.values.fill(t[at++]);
        } else {
            for (std::size_t i = 0; i < 4; ++i) op.values[i] = t[at++];
        }
        op.swizzle = {0, 1, 2, 3};
        return true;
    }
    const std::uint32_t idx_dim = (token >> 20) & 3u;
    for (std::uint32_t i = 0; i < idx_dim; ++i) {
        if (((token >> (22u + 3u * i)) & 7u) != 0u) {
            return set_err(err, "relative index");
        }
        if (at >= t.size()) return set_err(err, "truncated operand index");
        op.index.push_back(t[at++]);
    }
    return true;
}

[[gnu::cold]] bool parse_shader(std::span<const std::uint8_t> bytes, ParsedShader& s, std::string& err) {
    s = ParsedShader{};
    if (bytes.size() < 32 || magic_of(bytes) != kDxbcMagic) return set_err(err, "not DXBC");
    const std::uint32_t nchunks = read_u32(bytes, 28);
    if (32u + 4u * static_cast<std::size_t>(nchunks) > bytes.size()) return set_err(err, "truncated DXBC header");
    std::span<const std::uint8_t> shex, rdef;
    for (std::uint32_t i = 0; i < nchunks; ++i) {
        const std::uint32_t at = read_u32(bytes, 32u + 4u * i);
        if (static_cast<std::size_t>(at) + 8 > bytes.size()) return set_err(err, "truncated chunk");
        const std::uint32_t csz = read_u32(bytes, at + 4);
        if (static_cast<std::size_t>(at) + 8 + csz > bytes.size()) return set_err(err, "truncated chunk body");
        const auto body = bytes.subspan(at + 8, csz);
        if (std::memcmp(bytes.data() + at, "SHEX", 4) == 0 ||
            (shex.empty() && std::memcmp(bytes.data() + at, "SHDR", 4) == 0)) {
            shex = body;
        } else if (std::memcmp(bytes.data() + at, "RDEF", 4) == 0) {
            rdef = body;
        }
    }
    if (shex.size() < 8) return set_err(err, "no code");
    std::vector<std::uint32_t> t(shex.size() / 4);
    std::memcpy(t.data(), shex.data(), t.size() * 4);
    if (t.size() < 2 || t[1] > t.size()) return set_err(err, "invalid token length");

    for (std::size_t at = 2; at < t[1];) {
        const std::uint32_t token = t[at];
        const std::uint32_t code = token & 0x7ffu;
        const std::uint32_t len = (token >> 24) & 0x7fu;
        const std::size_t end = at + len;
        if (!is_known_op(code) || len == 0 || end > t[1]) {
            return set_err(err, "instruction " + std::to_string(code));
        }
        std::size_t i = at + 1;
        std::array<std::int32_t, 2> offset{0, 0};
        std::uint32_t more = token >> 31;
        while (more) {
            if (i >= end) return set_err(err, "truncated opcode extension");
            const std::uint32_t ext = t[i++];
            more = ext >> 31;
            if ((ext & 0x3fu) == 1u) {
                offset[0] = static_cast<std::int32_t>(ext << 19) >> 28;
                offset[1] = static_cast<std::int32_t>(ext << 15) >> 28;
            }
        }
        if (code == OP_DCL_THREAD_GROUP) {
            if (i + 3 > end) return set_err(err, "truncated dcl_thread_group");
            s.group = {t[i], t[i + 1], t[i + 2]};
            for (const std::uint32_t side : s.group)
                if (side == 0 || side > 1024) return set_err(err, "thread group");
        } else if (code == OP_DCL_RESOURCE) {
            s.textures++;
        } else if (code == OP_DCL_SAMPLER) {
            s.samplers++;
        } else if (code == OP_DCL_UAV_TYPED) {
            s.uavs++;
        } else if (code == OP_DCL_CONSTANT_BUFFER) {
            Operand op;
            if (!read_operand(t, i, op, err)) return false;
            if (op.index.size() < 2 || op.index[0] != 0) {
                return set_err(err, "constant buffer " + std::to_string(op.index.empty() ? 999u : op.index[0]));
            }
            s.cbuffer = op.index[1];
            if (s.cbuffer > kMaxCBufferVec4) return set_err(err, "constant buffer size");
        } else if (code == OP_DCL_TGSM_STRUCTURED) {
            Operand op;
            if (!read_operand(t, i, op, err)) return false;
            if (i + 2 > end) return set_err(err, "truncated dcl_tgsm_structured");
            s.has_tgsm = true;
            s.tgsm_stride = t[i];
            s.tgsm_count = t[i + 1];
            if (s.tgsm_stride < 4 || s.tgsm_stride % 4 || s.tgsm_count == 0 ||
                std::uint64_t(s.tgsm_stride / 4) * s.tgsm_count > kMaxTgsmWords)
                return set_err(err, "thread group memory");
        } else if (!is_dcl_op(code)) {
            Instruction inst;
            inst.code = code;
            inst.control = (token >> 11) & 0x1fffu;
            inst.offset = offset;
            while (i < end) {
                Operand op;
                if (!read_operand(t, i, op, err)) return false;
                inst.operands.push_back(std::move(op));
            }
            if (i != end || inst.operands.size() < operands_of(code))
                return set_err(err, "operands of instruction " + std::to_string(code));
            s.instructions.push_back(std::move(inst));
        }
        at = end;
    }

    if (s.textures > kMaxBindings || s.samplers > kMaxBindings || s.uavs > kMaxBindings)
        return set_err(err, "too many bindings");

    if (rdef.size() >= 16) {
        const std::uint32_t count = read_u32(rdef, 8);
        const std::uint32_t base = read_u32(rdef, 12);
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::size_t at = static_cast<std::size_t>(base) + 32u * i;
            if (at + 24 > rdef.size()) break;
            const std::uint32_t start = read_u32(rdef, at);
            const std::uint32_t rtype = read_u32(rdef, at + 4);
            const std::uint32_t bind = read_u32(rdef, at + 20);
            char kind = 0;
            if (rtype == 0) kind = 'b';
            else if (rtype == 2) kind = 't';
            else if (rtype == 3) kind = 's';
            else if (rtype == 4) kind = 'u';
            if (!kind || start >= rdef.size()) continue;
            std::size_t z = start;
            while (z < rdef.size() && rdef[z] != 0 && z - start < 128) ++z;
            std::string key;
            key.push_back(kind);
            key += std::to_string(bind);
            s.names[key] = std::string(reinterpret_cast<const char*>(rdef.data() + start), z - start);
        }
    }
    return true;
}

std::string signature_of(const ParsedShader& s) {
    return std::to_string(s.textures) + " " + std::to_string(s.samplers) + " " +
           std::to_string(s.uavs) + " " + std::to_string(s.group[0]) + " " +
           std::to_string(s.group[1]) + " " + std::to_string(s.group[2]);
}

// --- SPIR-V emitter ----------------------------------------------------------
using WordList = std::vector<std::uint32_t>;

void append_text_words(WordList& out, const std::string& text) {
    const std::size_t nw = (text.size() >> 2) + 1;
    const std::size_t base = out.size();
    out.resize(base + nw, 0u);
    for (std::size_t i = 0; i < text.size(); ++i) {
        out[base + (i >> 2)] |= static_cast<std::uint32_t>(static_cast<unsigned char>(text[i])) << (8u * (i & 3u));
    }
}

WordList make_inst(std::uint32_t op, std::initializer_list<std::uint32_t> args) {
    WordList w;
    w.reserve(1 + args.size());
    w.push_back((static_cast<std::uint32_t>(args.size() + 1) << 16) | op);
    w.insert(w.end(), args.begin(), args.end());
    return w;
}

WordList make_inst_vec(std::uint32_t op, const WordList& args) {
    WordList w;
    w.reserve(1 + args.size());
    w.push_back((static_cast<std::uint32_t>(args.size() + 1) << 16) | op);
    w.insert(w.end(), args.begin(), args.end());
    return w;
}

std::vector<std::uint8_t> assemble(std::uint32_t bound, const std::vector<WordList>& parts) {
    WordList words;
    words.push_back(kSpirvMagic);
    words.push_back(0x00010000u);
    words.push_back(0u);
    words.push_back(bound);
    words.push_back(0u);
    for (const auto& p : parts) words.insert(words.end(), p.begin(), p.end());
    std::vector<std::uint8_t> bytes(words.size() * 4);
    std::memcpy(bytes.data(), words.data(), bytes.size());
    return bytes;
}

[[gnu::cold]] std::vector<std::uint8_t> empty_module(bool float16) {
    std::vector<WordList> parts;
    parts.push_back(make_inst(17, {1}));
    if (float16) parts.push_back(make_inst(17, {9}));
    parts.push_back(make_inst(14, {0, 1}));
    {
        WordList args{5, 4};
        append_text_words(args, "main");
        parts.push_back(make_inst_vec(15, args));
    }
    parts.push_back(make_inst(16, {4, 17, 1, 1, 1}));
    parts.push_back(make_inst(19, {1}));
    parts.push_back(make_inst(33, {2, 1}));
    parts.push_back(make_inst(54, {1, 4, 0, 2}));
    parts.push_back(make_inst(248, {5}));
    parts.push_back(make_inst(253, {}));
    parts.push_back(make_inst(56, {}));
    return assemble(6, parts);
}

std::uint32_t float_bits(std::int32_t signed_val) noexcept {
    const float f = static_cast<float>(signed_val);
    std::uint32_t bits = 0;
    std::memcpy(&bits, &f, 4);
    return bits;
}

[[gnu::cold]] bool to_spirv(const ParsedShader& s, std::uint32_t format,
              std::vector<std::uint8_t>& out_bytes, std::string& err) {
    std::uint32_t next = 1;
    auto id = [&]() { return next++; };

    std::vector<WordList> names, decorations, globals;
    std::unordered_map<std::string, std::uint32_t> known;

    auto global_sym = [&](const std::string& key, auto&& make_fn) -> std::uint32_t {
        auto it = known.find(key);
        if (it != known.end()) return it->second;
        const std::uint32_t r = id();
        known.emplace(key, r);
        globals.push_back(make_fn(r));
        return r;
    };

    const std::uint32_t tVoid = global_sym("void", [](std::uint32_t r) { return make_inst(19, {r}); });
    const std::uint32_t tBool = global_sym("bool", [](std::uint32_t r) { return make_inst(20, {r}); });
    const std::uint32_t tUint = global_sym("uint", [](std::uint32_t r) { return make_inst(21, {r, 32, 0}); });
    const std::uint32_t tInt  = global_sym("int",  [](std::uint32_t r) { return make_inst(21, {r, 32, 1}); });
    const std::uint32_t tFloat = global_sym("float", [](std::uint32_t r) { return make_inst(22, {r, 32}); });

    auto vector_t = [&](std::uint32_t type, std::uint32_t n) {
        return global_sym("v " + std::to_string(type) + " " + std::to_string(n),
                          [&](std::uint32_t r) { return make_inst(23, {r, type, n}); });
    };
    auto pointer_t = [&](std::uint32_t storage, std::uint32_t type) {
        return global_sym("p " + std::to_string(storage) + " " + std::to_string(type),
                          [&](std::uint32_t r) { return make_inst(32, {r, storage, type}); });
    };
    auto constant_t = [&](std::uint32_t type, std::uint32_t bits) {
        return global_sym("c " + std::to_string(type) + " " + std::to_string(bits),
                          [&](std::uint32_t r) { return make_inst(43, {type, r, bits}); });
    };
    auto uint_c = [&](std::uint32_t n) { return constant_t(tUint, n); };

    const std::uint32_t vec4 = vector_t(tFloat, 4);
    const std::uint32_t ivec2 = vector_t(tInt, 2);
    const std::uint32_t uvec3 = vector_t(tUint, 3);

    auto variable = [&](std::uint32_t type, std::uint32_t storage, const std::string& name,
                        std::initializer_list<std::pair<std::uint32_t, std::uint32_t>> decos) {
        const std::uint32_t r = id();
        globals.push_back(make_inst(59, {pointer_t(storage, type), r, storage}));
        if (!name.empty()) {
            WordList args{r};
            append_text_words(args, name);
            names.push_back(make_inst_vec(5, args));
        }
        for (const auto& [d, v] : decos) decorations.push_back(make_inst(71, {r, d, v}));
        return r;
    };

    auto bound_var = [&](std::uint32_t type, std::uint32_t storage, char kind,
                         std::uint32_t i, std::uint32_t base) {
        std::string key;
        key.push_back(kind);
        key += std::to_string(i);
        auto it = s.names.find(key);
        return variable(type, storage, it != s.names.end() ? it->second : key,
                        {{34u, 0u}, {33u, base + i}});
    };

    std::vector<std::uint32_t> samplers, textures, uavs;
    const std::uint32_t tSampler = s.samplers ? global_sym("sampler", [](std::uint32_t r) { return make_inst(26, {r}); }) : 0;
    const std::uint32_t tTexture = s.textures ? global_sym("texture", [&](std::uint32_t r) { return make_inst(25, {r, tFloat, 1, 2, 0, 0, 1, 0}); }) : 0;
    const std::uint32_t tSampled = s.textures ? global_sym("sampled", [&](std::uint32_t r) { return make_inst(27, {r, tTexture}); }) : 0;
    const std::uint32_t tImage   = s.uavs ? global_sym("image", [&](std::uint32_t r) { return make_inst(25, {r, tFloat, 1, 2, 0, 0, 2, format}); }) : 0;

    for (std::uint32_t i = 0; i < s.samplers; ++i) samplers.push_back(bound_var(tSampler, 0, 's', i, 16));
    for (std::uint32_t i = 0; i < s.textures; ++i) textures.push_back(bound_var(tTexture, 0, 't', i, 32));
    for (std::uint32_t i = 0; i < s.uavs; ++i)     uavs.push_back(bound_var(tImage, 0, 'u', i, 48));

    std::uint32_t buffer = 0, shared = 0;
    if (s.cbuffer) {
        const std::uint32_t arr = global_sym("cb array", [&](std::uint32_t r) {
            decorations.push_back(make_inst(71, {r, 6, 16}));
            return make_inst(28, {r, vec4, uint_c(s.cbuffer)});
        });
        const std::uint32_t blk = global_sym("cb", [&](std::uint32_t r) { return make_inst(30, {r, arr}); });
        decorations.push_back(make_inst(71, {blk, 2}));
        decorations.push_back(make_inst(72, {blk, 0, 35, 0}));
        buffer = bound_var(blk, 2, 'b', 0, 0);
    }
    if (s.has_tgsm) {
        const std::uint32_t len = uint_c((s.tgsm_stride / 4u) * s.tgsm_count);
        const std::uint32_t gs_t = global_sym("gs", [&](std::uint32_t r) { return make_inst(28, {r, tFloat, len}); });
        shared = variable(gs_t, 4, "gs", {});
    }

    std::map<std::uint32_t, std::uint32_t> inputs;
    auto input_var = [&](std::uint32_t type) {
        auto it = inputs.find(type);
        if (it != inputs.end()) return it->second;
        const std::uint32_t r = variable(uvec3, 1, "", {{11u, type == kThread ? 28u : 27u}});
        inputs.emplace(type, r);
        return r;
    };

    struct Conversion {
        std::uint32_t scope;
        std::uint32_t id;
    };
    struct Val {
        char kind = 'k';  // 'f', 'u', 'k'
        std::uint32_t id = 0;
        std::uint32_t bits = 0;
        std::uint32_t from_vec = 0;
        std::uint32_t from_comp = 0;
        bool has_from = false;
        std::shared_ptr<std::vector<Conversion>> other;
    };
    auto make_F = [](std::uint32_t r) {
        Val v;
        v.kind = 'f';
        v.id = r;
        v.other = std::make_shared<std::vector<Conversion>>();
        return v;
    };
    auto make_U = [](std::uint32_t r) {
        Val v;
        v.kind = 'u';
        v.id = r;
        v.other = std::make_shared<std::vector<Conversion>>();
        return v;
    };
    auto make_K = [](std::uint32_t b) {
        Val v;
        v.kind = 'k';
        v.bits = b;
        return v;
    };
    auto same_val = [](const Val& a, const Val& b) -> bool {
        if (a.kind != b.kind) return false;
        if (a.kind == 'k') return a.bits == b.bits;
        return a.id == b.id;
    };

    std::vector<WordList> code;
    auto push_op = [&](std::uint32_t op, std::initializer_list<std::uint32_t> args) {
        code.push_back(make_inst(op, args));
    };
    auto push_op_vec = [&](std::uint32_t op, const WordList& args) {
        code.push_back(make_inst_vec(op, args));
    };
    auto make_res = [&](std::uint32_t op, std::uint32_t type, std::initializer_list<std::uint32_t> args) {
        const std::uint32_t r = id();
        WordList w;
        w.reserve(2 + args.size());
        w.push_back(type);
        w.push_back(r);
        w.insert(w.end(), args.begin(), args.end());
        push_op_vec(op, w);
        return r;
    };
    auto make_res_vec = [&](std::uint32_t op, std::uint32_t type, const WordList& args) {
        const std::uint32_t r = id();
        WordList w;
        w.reserve(2 + args.size());
        w.push_back(type);
        w.push_back(r);
        w.insert(w.end(), args.begin(), args.end());
        push_op_vec(op, w);
        return r;
    };

    const std::uint32_t extended = id();
    auto glsl = [&](std::uint32_t fn, std::initializer_list<std::uint32_t> args) {
        WordList w;
        w.reserve(2 + args.size());
        w.push_back(extended);
        w.push_back(fn);
        w.insert(w.end(), args.begin(), args.end());
        return make_res_vec(12, tFloat, w);
    };

    std::vector<std::uint32_t> scopes{0};
    std::uint32_t scope_count = 0;

    auto as_type = [&](const Val& v, char type) -> std::uint32_t {
        if (v.kind == 'k') return constant_t(type == 'f' ? tFloat : tUint, v.bits);
        if (v.kind == type) return v.id;
        if (v.other) {
            for (const auto& c : *v.other) {
                if (std::find(scopes.begin(), scopes.end(), c.scope) != scopes.end()) return c.id;
            }
        }
        const std::uint32_t r = make_res(124, type == 'f' ? tFloat : tUint, {v.id});
        if (v.other) v.other->push_back({scopes.back(), r});
        return r;
    };

    using RegMap = std::map<std::uint32_t, Val>;
    RegMap regs;
    const std::uint32_t start = id();
    std::uint32_t label = start;

    auto read_val = [&](const Operand& op, std::uint32_t comp, char type, Val& out) -> bool {
        const std::uint32_t c = op.swizzle[comp];
        switch (op.type) {
        case kTemp: {
            if (op.index.empty()) return set_err(err, "missing temp index");
            auto it = regs.find(4u * op.index[0] + c);
            out = (it != regs.end()) ? it->second : make_K(0);
            break;
        }
        case kImm32:
            out = make_K(op.values[comp]);
            break;
        case kCBuffer: {
            if (op.index.size() < 2 || op.index[0] != 0 || op.index[1] >= s.cbuffer)
                return set_err(err, "constant buffer index");
            const std::uint32_t addr = make_res(65, pointer_t(2, tFloat), {buffer, uint_c(0), uint_c(op.index[1]), uint_c(c)});
            out = make_F(make_res(61, tFloat, {addr}));
            break;
        }
        case kThread:
        case kLocal: {
            if (c > 2) return set_err(err, "fourth component of a thread id");
            const std::uint32_t loaded = make_res(61, uvec3, {input_var(op.type)});
            out = make_U(make_res(81, tUint, {loaded, c}));
            break;
        }
        default:
            return set_err(err, "operand " + std::to_string(op.type));
        }
        if (op.abs || op.negate) {
            if (type != 'f') return set_err(err, "modifier of an integer");
            std::uint32_t r = as_type(out, 'f');
            if (op.abs) r = glsl(4, {r});
            if (op.negate) r = make_res(127, tFloat, {r});
            out = make_F(r);
        }
        return true;
    };

    auto read_f = [&](const Operand& op, std::uint32_t c, std::uint32_t& out) -> bool {
        Val v;
        if (!read_val(op, c, 'f', v)) return false;
        out = as_type(v, 'f');
        return true;
    };
    auto read_u = [&](const Operand& op, std::uint32_t c, std::uint32_t& out) -> bool {
        Val v;
        if (!read_val(op, c, 'u', v)) return false;
        out = as_type(v, 'u');
        return true;
    };
    auto is_float_mod = [](const Operand& op) { return op.abs || op.negate; };

    auto read_floats = [&](const Operand& op, std::uint32_t n, std::uint32_t& out) -> bool {
        std::array<Val, 4> vals;
        for (std::uint32_t c = 0; c < n; ++c) {
            if (!read_val(op, c, 'f', vals[c])) return false;
        }
        if (n == 4 && vals[0].has_from) {
            const std::uint32_t fv = vals[0].from_vec;
            bool match = true;
            for (std::uint32_t c = 0; c < 4; ++c) {
                if (!vals[c].has_from || vals[c].from_vec != fv || vals[c].from_comp != c) {
                    match = false;
                    break;
                }
            }
            if (match) { out = fv; return true; }
        }
        WordList ids;
        ids.reserve(n);
        bool all_k = true;
        for (std::uint32_t c = 0; c < n; ++c) {
            ids.push_back(as_type(vals[c], 'f'));
            if (vals[c].kind != 'k') all_k = false;
        }
        const std::uint32_t type = vector_t(tFloat, n);
        if (all_k) {
            std::string key = "comp " + std::to_string(type);
            for (std::uint32_t x : ids) key += " " + std::to_string(x);
            out = global_sym(key, [&](std::uint32_t r) {
                WordList w{type, r};
                w.insert(w.end(), ids.begin(), ids.end());
                return make_inst_vec(44, w);
            });
            return true;
        }
        out = make_res_vec(80, type, ids);
        return true;
    };

    auto read_addr = [&](const Operand& op, std::uint32_t& out) -> bool {
        std::uint32_t x = 0, y = 0;
        if (!read_u(op, 0, x) || !read_u(op, 1, y)) return false;
        out = make_res(80, ivec2, {make_res(124, tInt, {x}), make_res(124, tInt, {y})});
        return true;
    };

    auto write_dst = [&](const Operand& op, auto&& compute_fn) -> bool {
        if (op.type == kNull) return true;
        if (op.type != kTemp || op.index.empty()) return set_err(err, "destination " + std::to_string(op.type));
        std::array<Val, 4> computed;
        std::array<bool, 4> active{false, false, false, false};
        for (std::uint32_t c = 0; c < 4; ++c) {
            if ((op.mask >> c) & 1u) {
                if (!compute_fn(c, computed[c])) return false;
                active[c] = true;
            }
        }
        for (std::uint32_t c = 0; c < 4; ++c) {
            if (active[c]) regs[4u * op.index[0] + c] = std::move(computed[c]);
        }
        return true;
    };

    // The register number of a texture, sampler or UAV operand, declared.
    auto bound_at = [&](const Operand& op, std::uint32_t type, const std::vector<std::uint32_t>& of,
                        std::uint32_t& out) -> bool {
        if (op.type != type || op.index.empty() || op.index[0] >= of.size())
            return set_err(err, "binding of operand " + std::to_string(op.type));
        out = of[op.index[0]];
        return true;
    };

    auto make_mask = [&](std::uint32_t cond) {
        return make_U(make_res(169, tUint, {cond, uint_c(0xffffffffu), uint_c(0u)}));
    };

    auto shifted_addr = [&](const Operand& idx, const Operand& off, std::uint32_t comp, std::uint32_t& out) -> bool {
        std::uint32_t ui = 0, uo = 0;
        if (!s.has_tgsm) return set_err(err, "thread group memory not declared");
        if (!read_u(idx, 0, ui) || !read_u(off, 0, uo)) return false;
        const std::uint32_t elem = make_res(132, tUint, {ui, uint_c(s.tgsm_stride / 4u)});
        const std::uint32_t word = make_res(194, tUint, {uo, uint_c(2u)});
        const std::uint32_t sum = make_res(128, tUint, {make_res(128, tUint, {elem, word}), uint_c(comp)});
        out = make_res(65, pointer_t(4, tFloat), {shared, sum});
        return true;
    };

    struct Side {
        std::vector<WordList> code;
        RegMap regs;
        std::uint32_t label = 0;
        std::uint32_t scope = 0;
    };
    struct IfFrame {
        std::vector<WordList> code;
        RegMap regs;
        std::uint32_t label = 0;
        std::uint32_t condition = 0;
        std::uint32_t first = 0;
        std::uint32_t second = 0;
        bool has_then = false;
        Side then_side;
    };
    std::vector<IfFrame> ifs;

    auto close_side = [&]() -> Side {
        Side sd;
        sd.code = std::move(code);
        sd.regs = std::move(regs);
        sd.label = label;
        sd.scope = scopes.back();
        scopes.pop_back();
        return sd;
    };
    auto open_side = [&](const RegMap& before_regs) -> std::uint32_t {
        code.clear();
        label = id();
        regs = before_regs;
        scopes.push_back(++scope_count);
        push_op(248, {label});
        return label;
    };

    for (std::size_t idx = 0; idx < s.instructions.size(); ++idx) {
        const auto& ins = s.instructions[idx];
        const auto& o = ins.operands;
        switch (ins.code) {
        case OP_MOV:
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) { return read_val(o[1], c, is_float_mod(o[1]) ? 'f' : 'u', v); }))
                return false;
            break;
        case OP_MOVC:
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t t = 0, a = 0, b = 0;
                if (!read_u(o[1], c, t) || !read_f(o[2], c, a) || !read_f(o[3], c, b)) return false;
                const std::uint32_t cond = make_res(171, tBool, {t, uint_c(0)});
                v = make_F(make_res(169, tFloat, {cond, a, b}));
                return true;
            })) return false;
            break;
        case OP_ADD: case OP_MUL: case OP_DIV: {
            const std::uint32_t spv_op = (ins.code == OP_ADD) ? 129u : (ins.code == OP_MUL) ? 133u : 136u;
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0, b = 0;
                if (!read_f(o[1], c, a) || !read_f(o[2], c, b)) return false;
                v = make_F(make_res(spv_op, tFloat, {a, b}));
                return true;
            })) return false;
            break;
        }
        case OP_MAD:
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0, b = 0, e = 0;
                if (!read_f(o[1], c, a) || !read_f(o[2], c, b) || !read_f(o[3], c, e)) return false;
                v = make_F(make_res(129, tFloat, {make_res(133, tFloat, {a, b}), e}));
                return true;
            })) return false;
            break;
        case OP_MIN: case OP_MAX: {
            const std::uint32_t fn = (ins.code == OP_MIN) ? 37u : 40u;
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0, b = 0;
                if (!read_f(o[1], c, a) || !read_f(o[2], c, b)) return false;
                v = make_F(glsl(fn, {a, b}));
                return true;
            })) return false;
            break;
        }
        case OP_EXP: case OP_LOG: {
            const std::uint32_t fn = (ins.code == OP_EXP) ? 29u : 30u;
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0;
                if (!read_f(o[1], c, a)) return false;
                v = make_F(glsl(fn, {a}));
                return true;
            })) return false;
            break;
        }
        case OP_DP3: case OP_DP4: {
            const std::uint32_t n = (ins.code == OP_DP3) ? 3u : 4u;
            std::uint32_t va = 0, vb = 0;
            if (!read_floats(o[1], n, va) || !read_floats(o[2], n, vb)) return false;
            const Val res = make_F(make_res(148, tFloat, {va, vb}));
            if (!write_dst(o[0], [&](std::uint32_t, Val& v) { v = res; return true; })) return false;
            break;
        }
        case OP_GE:
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0, b = 0;
                if (!read_f(o[1], c, a) || !read_f(o[2], c, b)) return false;
                v = make_mask(make_res(190, tBool, {a, b}));
                return true;
            })) return false;
            break;
        case OP_IEQ: case OP_INE: {
            const std::uint32_t spv_op = (ins.code == OP_IEQ) ? 170u : 171u;
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0, b = 0;
                if (!read_u(o[1], c, a) || !read_u(o[2], c, b)) return false;
                v = make_mask(make_res(spv_op, tBool, {a, b}));
                return true;
            })) return false;
            break;
        }
        case OP_IADD: case OP_AND: {
            const std::uint32_t spv_op = (ins.code == OP_IADD) ? 128u : 199u;
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0, b = 0;
                if (!read_u(o[1], c, a) || !read_u(o[2], c, b)) return false;
                v = make_U(make_res(spv_op, tUint, {a, b}));
                return true;
            })) return false;
            break;
        }
        case OP_ISHL: case OP_USHR: {
            const std::uint32_t spv_op = (ins.code == OP_ISHL) ? 196u : 194u;
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0, b = 0;
                if (!read_u(o[1], c, a) || !read_u(o[2], c, b)) return false;
                v = make_U(make_res(spv_op, tUint, {a, make_res(199, tUint, {b, uint_c(31)})}));
                return true;
            })) return false;
            break;
        }
        case OP_IMUL:
            if (o[0].type != kNull) return set_err(err, "64-bit product");
            if (!write_dst(o[1], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0, b = 0;
                if (!read_u(o[2], c, a) || !read_u(o[3], c, b)) return false;
                v = make_U(make_res(132, tUint, {a, b}));
                return true;
            })) return false;
            break;
        case OP_IMAD:
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0, b = 0, e = 0;
                if (!read_u(o[1], c, a) || !read_u(o[2], c, b) || !read_u(o[3], c, e)) return false;
                v = make_U(make_res(128, tUint, {make_res(132, tUint, {a, b}), e}));
                return true;
            })) return false;
            break;
        case OP_UDIV:
            if (o[0].type != kNull && o[1].type != kNull) return set_err(err, "udiv with two results");
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0, b = 0;
                if (!read_u(o[2], c, a) || !read_u(o[3], c, b)) return false;
                v = make_U(make_res(134, tUint, {a, b}));
                return true;
            })) return false;
            if (!write_dst(o[1], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0, b = 0;
                if (!read_u(o[2], c, a) || !read_u(o[3], c, b)) return false;
                v = make_U(make_res(137, tUint, {a, b}));
                return true;
            })) return false;
            break;
        case OP_ITOF:
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                Val raw;
                if (!read_val(o[1], c, 'u', raw)) return false;
                if (raw.kind == 'k') {
                    v = make_K(float_bits(static_cast<std::int32_t>(raw.bits)));
                } else {
                    v = make_F(make_res(111, tFloat, {make_res(124, tInt, {as_type(raw, 'u')})}));
                }
                return true;
            })) return false;
            break;
        case OP_UTOF:
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t a = 0;
                if (!read_u(o[1], c, a)) return false;
                v = make_F(make_res(112, tFloat, {a}));
                return true;
            })) return false;
            break;
        case OP_RESINFO: {
            if (ins.control != 0) return set_err(err, "resinfo " + std::to_string(ins.control));
            std::uint32_t lvl = 0;
            if (!read_u(o[1], 0, lvl)) return false;
            std::uint32_t tex = 0;
            if (!bound_at(o[2], kResource, textures, tex)) return false;
            const std::uint32_t sz = make_res(103, ivec2, {make_res(61, tTexture, {tex}), make_res(124, tInt, {lvl})});
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                const std::uint32_t comp = o[2].swizzle[c];
                if (comp > 1) return set_err(err, "levels of a texture");
                v = make_F(make_res(111, tFloat, {make_res(81, tInt, {sz, comp})}));
                return true;
            })) return false;
            break;
        }
        case OP_SAMPLE_L: {
            std::uint32_t tex = 0, samp = 0;
            if (!bound_at(o[2], kResource, textures, tex) || !bound_at(o[3], kSampler, samplers, samp)) return false;
            const std::uint32_t sampled = make_res(86, tSampled, {make_res(61, tTexture, {tex}), make_res(61, tSampler, {samp})});
            std::uint32_t place = 0, lod = 0;
            if (!read_floats(o[1], 2, place) || !read_f(o[4], 0, lod)) return false;
            WordList args{sampled, place};
            std::uint32_t kinds = 2u;
            WordList extra{lod};
            if (ins.offset[0] || ins.offset[1]) {
                kinds |= 8u;
                const std::uint32_t x = constant_t(tInt, static_cast<std::uint32_t>(ins.offset[0]));
                const std::uint32_t y = constant_t(tInt, static_cast<std::uint32_t>(ins.offset[1]));
                const std::uint32_t off_c = global_sym("off " + std::to_string(x) + " " + std::to_string(y),
                                                       [&](std::uint32_t r) { return make_inst(44, {ivec2, r, x, y}); });
                extra.push_back(off_c);
            }
            args.push_back(kinds);
            args.insert(args.end(), extra.begin(), extra.end());
            const std::uint32_t texel = make_res_vec(88, vec4, args);
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                const std::uint32_t comp = o[2].swizzle[c];
                v = make_F(make_res(81, tFloat, {texel, comp}));
                v.has_from = true;
                v.from_vec = texel;
                v.from_comp = comp;
                return true;
            })) return false;
            break;
        }
        case OP_STORE_UAV_TYPED: {
            std::uint32_t addr = 0, val = 0, uav = 0;
            if (!bound_at(o[0], kUav, uavs, uav)) return false;
            if (!read_addr(o[1], addr) || !read_floats(o[2], 4, val)) return false;
            push_op(99, {make_res(61, tImage, {uav}), addr, val});
            break;
        }
        case OP_LD_STRUCTURED:
            if (o[3].type != kTgsm) return set_err(err, "structured buffer");
            if (!write_dst(o[0], [&](std::uint32_t c, Val& v) {
                std::uint32_t addr = 0;
                if (!shifted_addr(o[1], o[2], o[3].swizzle[c], addr)) return false;
                v = make_F(make_res(61, tFloat, {addr}));
                return true;
            })) return false;
            break;
        case OP_STORE_STRUCTURED:
            if (o[0].type != kTgsm) return set_err(err, "structured buffer");
            for (std::uint32_t c = 0; c < 4; ++c) {
                if ((o[0].mask >> c) & 1u) {
                    std::uint32_t addr = 0, fv = 0;
                    if (!shifted_addr(o[1], o[2], c, addr) || !read_f(o[3], c, fv)) return false;
                    push_op(62, {addr, fv});
                }
            }
            break;
        case OP_SYNC:
            if (ins.control != 3) return set_err(err, "sync " + std::to_string(ins.control));
            push_op(224, {uint_c(2), uint_c(2), uint_c(0x108)});
            break;
        case OP_IF: {
            std::uint32_t test = 0;
            if (!read_u(o[0], 0, test)) return false;
            const std::uint32_t cond = make_res((ins.control & 0x80u) ? 171u : 170u, tBool, {test, uint_c(0)});
            IfFrame frame;
            frame.code = std::move(code);
            frame.regs = regs;
            frame.label = label;
            frame.condition = cond;
            frame.first = open_side(frame.regs);
            ifs.push_back(std::move(frame));
            break;
        }
        case OP_ELSE: {
            if (ifs.empty() || ifs.back().has_then) return set_err(err, "unmatched else");
            IfFrame& frame = ifs.back();
            frame.then_side = close_side();
            frame.has_then = true;
            frame.second = open_side(frame.regs);
            break;
        }
        case OP_ENDIF: {
            if (ifs.empty()) return set_err(err, "unmatched endif");
            IfFrame frame = std::move(ifs.back());
            ifs.pop_back();
            const std::uint32_t merge = id();
            Side last = close_side();
            Side before_side;
            before_side.code = std::move(frame.code);
            before_side.regs = std::move(frame.regs);
            before_side.label = frame.label;
            before_side.scope = scopes.back();

            Side* b0 = &last;
            Side* b1 = frame.has_then ? &frame.then_side : &before_side;
            if (frame.has_then) {
                b0 = &frame.then_side;
                b1 = &last;
            }

            std::set<std::uint32_t> keys;
            for (const auto& kv : b0->regs) keys.insert(kv.first);
            for (const auto& kv : b1->regs) keys.insert(kv.first);

            std::vector<WordList> phis;
            RegMap merged = before_side.regs;
            for (std::uint32_t key : keys) {
                auto it0 = b0->regs.find(key);
                auto it1 = b1->regs.find(key);
                const Val v0 = (it0 != b0->regs.end()) ? it0->second : make_K(0);
                const Val v1 = (it1 != b1->regs.end()) ? it1->second : make_K(0);
                if (same_val(v0, v1)) continue;
                const char type = (v0.kind == 'f' || v1.kind == 'f') ? 'f' : 'u';
                const std::uint32_t r = id();

                auto emit_conv = [&](Side& sd, const Val& v) -> std::uint32_t {
                    code = std::move(sd.code);
                    scopes.push_back(sd.scope);
                    const std::uint32_t cv = as_type(v, type);
                    scopes.pop_back();
                    sd.code = std::move(code);
                    return cv;
                };
                const std::uint32_t c0 = emit_conv(*b0, v0);
                const std::uint32_t c1 = emit_conv(*b1, v1);
                phis.push_back(make_inst(245, {type == 'f' ? tFloat : tUint, r, c0, b0->label, c1, b1->label}));
                merged[key] = (type == 'f') ? make_F(r) : make_U(r);
            }

            if (frame.has_then) {
                frame.then_side.code.push_back(make_inst(249, {merge}));
            }
            last.code.push_back(make_inst(249, {merge}));

            before_side.code.push_back(make_inst(247, {merge, 0}));
            before_side.code.push_back(make_inst(250, {frame.condition, frame.first, frame.has_then ? frame.second : merge}));
            code = std::move(before_side.code);
            if (frame.has_then) {
                for (auto& part : frame.then_side.code) code.push_back(std::move(part));
            }
            for (auto& part : last.code) code.push_back(std::move(part));
            label = merge;
            push_op(248, {merge});
            for (auto& p : phis) code.push_back(std::move(p));
            regs = std::move(merged);
            break;
        }
        case OP_RET:
            if (idx != s.instructions.size() - 1) return set_err(err, "early return");
            break;
        default:
            return set_err(err, "op " + std::to_string(ins.code));
        }
    }

    if (!ifs.empty()) return set_err(err, "unmatched if");

    const std::uint32_t main_id = id();
    const std::uint32_t tMain = global_sym("main type", [&](std::uint32_t r) { return make_inst(33, {r, tVoid}); });

    std::vector<WordList> parts;
    parts.push_back(make_inst(17, {1}));
    if (format == 0) parts.push_back(make_inst(17, {56}));
    if (format > 4) parts.push_back(make_inst(17, {49}));
    parts.push_back(make_inst(17, {50}));
    {
        WordList args{extended};
        append_text_words(args, "GLSL.std.450");
        parts.push_back(make_inst_vec(11, args));
    }
    parts.push_back(make_inst(14, {0, 1}));
    {
        WordList args{5, main_id};
        append_text_words(args, "main");
        for (const auto& kv : inputs) args.push_back(kv.second);
        parts.push_back(make_inst_vec(15, args));
    }
    parts.push_back(make_inst(16, {main_id, 17, s.group[0], s.group[1], s.group[2]}));
    for (auto& x : names) parts.push_back(std::move(x));
    for (auto& x : decorations) parts.push_back(std::move(x));
    for (auto& x : globals) parts.push_back(std::move(x));
    parts.push_back(make_inst(54, {tVoid, main_id, 0, tMain}));
    parts.push_back(make_inst(248, {start}));
    for (auto& x : code) parts.push_back(std::move(x));
    parts.push_back(make_inst(253, {}));
    parts.push_back(make_inst(56, {}));

    out_bytes = assemble(next, parts);
    return true;
}

// --- Synthetic PE builder ----------------------------------------------------
std::vector<std::uint8_t> build_pe(const std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>>& modules) {
    constexpr std::size_t kHeader = 0x200;
    constexpr std::uint32_t kRva = 0x1000;
    const std::size_t n = modules.size();
    const std::size_t entries = 16 + 8 + 16 + 8 * n;
    const std::size_t data_entries = entries + 24 * n;
    const std::size_t start = data_entries + 16 * n;
    std::size_t size = start;
    for (const auto& [mid, b] : modules) { (void)mid; size += (b.size() + 15u) & ~std::size_t(15u); }

    std::vector<std::uint8_t> out(kHeader + size, 0);
    write_u16(out, 0, 0x5a4du);
    write_u32(out, 0x3c, 0x40u);
    write_u32(out, 0x40, kPeMagic);
    write_u16(out, 0x46, 1u);
    write_u16(out, 0x54, 240u);
    const std::size_t optional = 0x58;
    write_u16(out, optional, 0x20bu);
    write_u32(out, optional + 108, 16u);
    write_u32(out, optional + 128, kRva);
    write_u32(out, optional + 132, static_cast<std::uint32_t>(size));
    const std::size_t section = optional + 240;
    std::memcpy(out.data() + section, ".rsrc", 5);
    write_u32(out, section + 8, static_cast<std::uint32_t>(size));
    write_u32(out, section + 12, kRva);
    write_u32(out, section + 16, static_cast<std::uint32_t>(size));
    write_u32(out, section + 20, static_cast<std::uint32_t>(kHeader));

    auto dir = [&](std::size_t at, std::uint16_t count) {
        write_u16(out, kHeader + at + 14, count);
    };
    auto ent = [&](std::size_t at, std::uint32_t id, std::uint32_t child) {
        write_u32(out, kHeader + at, id);
        write_u32(out, kHeader + at + 4, child);
    };
    dir(0, 1);
    ent(16, kRcData, 0x80000000u | 24u);
    dir(24, static_cast<std::uint16_t>(n));
    std::size_t at = start;
    for (std::size_t i = 0; i < n; ++i) {
        const auto& [id, bytes] = modules[i];
        ent(40 + 8 * i, id, 0x80000000u | static_cast<std::uint32_t>(entries + 24 * i));
        dir(entries + 24 * i, 1);
        ent(entries + 24 * i + 16, 1033u, static_cast<std::uint32_t>(data_entries + 16 * i));
        write_u32(out, kHeader + data_entries + 16 * i, kRva + static_cast<std::uint32_t>(at));
        write_u32(out, kHeader + data_entries + 16 * i + 4, static_cast<std::uint32_t>(bytes.size()));
        if (!bytes.empty()) std::memcpy(out.data() + kHeader + at, bytes.data(), bytes.size());
        at += (bytes.size() + 15u) & ~std::size_t(15u);
    }
    return out;
}

}  // namespace

[[gnu::cold]] Form with_spirv(std::span<const std::uint8_t> dll,
                std::vector<std::uint8_t>& out_pe,
                std::string& err) {
    err.clear();
    out_pe.clear();
    std::map<std::uint32_t, std::span<const std::uint8_t>> resources;
    if (!read_resources(dll, resources, err)) return Form::kNone;

    for (const auto& [id, bytes] : resources) {
        (void)id;
        if (magic_of(bytes) == kSpirvMagic) {
            return Form::kHasSpirv;
        }
    }

    std::unordered_map<std::uint32_t, std::string> sig_cache;
    auto matches = [&](std::uint32_t id, std::size_t i) -> bool {
        auto it = resources.find(id);
        if (it == resources.end() || magic_of(it->second) != kDxbcMagic) return false;
        auto cit = sig_cache.find(id);
        if (cit == sig_cache.end()) {
            ParsedShader ps;
            std::string ignore;
            std::string sig = parse_shader(it->second, ps, ignore) ? signature_of(ps) : "";
            cit = sig_cache.emplace(id, std::move(sig)).first;
        }
        return cit->second == kShaders[i].signature;
    };

    std::vector<std::uint32_t> candidates;
    candidates.push_back(kUsualFirstId);
    for (const auto& [id, _] : resources) candidates.push_back(id);

    std::uint32_t first = 0;
    bool found = false;
    for (std::uint32_t cand : candidates) {
        bool ok = true;
        for (std::size_t i = 0; i < kShaderCount; ++i) {
            if (!matches(cand + static_cast<std::uint32_t>(i), i)) { ok = false; break; }
        }
        if (ok) { first = cand; found = true; break; }
    }
    if (!found) {
        set_err(err, "no LSFG shaders");
        return Form::kNone;
    }

    std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> modules;
    modules.reserve(98);
    for (std::uint32_t i = 0; i <= kShaderCount; ++i) {
        modules.emplace_back(303u + i, empty_module(true));
    }
    modules.emplace_back(352u, empty_module(false));
    for (std::uint32_t i = 0; i < kShaderCount; ++i) {
        ParsedShader ps;
        if (!parse_shader(resources[first + i], ps, err)) return Form::kNone;
        std::vector<std::uint8_t> spv;
        if (!to_spirv(ps, kShaders[i].format, spv, err)) return Form::kNone;
        modules.emplace_back(353u + i, std::move(spv));
    }

    out_pe = build_pe(modules);
    return Form::kConverted;
}

}  // namespace lsfg_dxbc
