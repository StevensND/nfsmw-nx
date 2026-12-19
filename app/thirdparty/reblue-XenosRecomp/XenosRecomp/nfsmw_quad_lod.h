// NFSMW: derivadas de quad fuera del control predicado de Xenos.
#pragma once
#include "banjo_pred_select.h"
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <unordered_map>

namespace nfsmw_quad_lod {
using banjo_pred_select::Trim;

// Separado del parser de pred-select: aqui tambien interesan las ramas b#
// y las condiciones arbitrarias. No se deduce uniformidad de un nombre g_*.
struct Node {
    enum Kind { Raw, Group, PredBlock } kind = Raw;
    std::string line, openLine, closeLine, condition;
    bool keep = false, uniform = false;
    std::vector<Node> children;
};

inline void ParseLevel(const std::vector<std::string_view> &lines, size_t &i,
                       std::vector<Node> &out, bool inGroup = false, std::string *close = nullptr) {
    while (i < lines.size()) {
        const std::string t(Trim(lines[i]));
        if (t == "}" && inGroup) {
            if (close) *close = std::string(lines[i]);
            ++i;
            return;
        }
        Node n;
        if (t.size() > 5 && t.substr(0, 4) == "if (" && t.back() == ')' &&
            i + 1 < lines.size() && Trim(lines[i + 1]) == "{") {
            n.kind = Node::PredBlock;
            n.line = std::string(lines[i++]);
            n.condition = t.substr(4, t.size() - 5);
            n.openLine = std::string(lines[i++]);
            ParseLevel(lines, i, n.children, true, &n.closeLine);
            n.keep = i < lines.size() && Trim(lines[i]).substr(0, 4) == "else";
        } else if (t == "{") {
            n.kind = Node::Group;
            n.openLine = std::string(lines[i++]);
            ParseLevel(lines, i, n.children, true, &n.closeLine);
        } else {
            n.line = std::string(lines[i++]);
        }
        out.push_back(std::move(n));
    }
}

// Mascara de componentes probados uniformes. Una escritura parcial no convierte
// en uniforme el resto del registro; las uniones incluyen el estado anterior.
struct Uniformity {
    using State = std::unordered_map<std::string, unsigned>;
    std::unordered_set<std::string> constants;
    bool deferredKills = false;

    bool Expression(std::string_view s, const State &state) const {
        static const std::unordered_set<std::string> pure = {
            "true", "false", "float", "float2", "float3", "float4", "int", "int2", "int3", "int4",
            "uint", "uint2", "uint3", "uint4", "bool", "asfloat", "asuint", "asint", "select",
            "and", "or", "any", "all", "abs", "min", "max", "clamp", "saturate", "rcp", "rsqrt",
            "sqrt", "log2", "exp2", "floor", "ceil", "round", "trunc", "frac", "dot", "xmul", "xdot",
            "mad", "xmad", "xmul_finite", "xmad_finite", "xaddzero",
            "sin", "cos", "isnan", "isinf", "FLT_MIN", "FLT_MAX"};
        for (size_t i = 0; i < s.size();) {
            const unsigned char ch = static_cast<unsigned char>(s[i]);
            if (std::isdigit(ch) || (s[i] == '.' && i + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[i+1])))) {
                // Numero HLSL, incluidos hexadecimales, sufijos y exponentes.
                ++i;
                while (i < s.size() && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '.' ||
                       ((s[i] == '+' || s[i] == '-') && (s[i-1] == 'e' || s[i-1] == 'E')))) ++i;
                continue;
            }
            if (!std::isalpha(ch) && s[i] != '_') {
                if (s[i] == '[' || s[i] == ']' || s[i] == ';' || s[i] == '{' || s[i] == '}') return false;
                ++i;
                continue;
            }
            const size_t begin = i++;
            while (i < s.size() && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '_')) ++i;
            const std::string token(s.substr(begin, i - begin));
            if (token == "a0" || token == "aL") return false;
            size_t after = i;
            while (after < s.size() && std::isspace(static_cast<unsigned char>(s[after]))) ++after;
            if (token == "g_SpecConstants" && constants.count(token) && s.substr(after, 2) == "()") {
                i = after + 2; // macro sin argumentos de shader_common.h
            } else if (token == "g_C" || token == "BOOL_BIT" || (constants.count(token) && after < s.size() && s[after] == '(')) {
                // Constantes indexadas: solo indice literal, nunca a0/aL ni
                // un temporal aun cuando ese temporal resulte uniforme.
                if (after == s.size() || s[after++] != '(') return false;
                while (after < s.size() && std::isspace(static_cast<unsigned char>(s[after]))) ++after;
                const size_t digits = after;
                while (after < s.size() && std::isdigit(static_cast<unsigned char>(s[after]))) ++after;
                if (digits == after) return false;
                if (after < s.size() && s[after] == 'u') ++after;
                while (after < s.size() && std::isspace(static_cast<unsigned char>(s[after]))) ++after;
                if (after == s.size() || s[after] != ')') return false;
                i = after + 1;
            } else if (!pure.count(token) && !constants.count(token)) {
                auto found = state.find(token);
                unsigned mask = 15;
                if (i < s.size() && s[i] == '.') {
                    mask = 0;
                    ++i;
                    while (i < s.size() && std::strchr("xyzw", s[i])) {
                        mask |= 1u << (std::strchr("xyzw", s[i++]) - "xyzw");
                    }
                    if (!mask) return false;
                }
                if (found == state.end() || (found->second & mask) != mask) return false;
            }
            // Swizzle de una constante o de un resultado de funcion.
            if (i < s.size() && s[i] == '.') {
                ++i;
                const size_t beginMask = i;
                while (i < s.size() && std::strchr("xyzw", s[i])) ++i;
                if (i == beginMask) return false;
            }
        }
        return true;
    }

    static State Merge(const State &a, const State &b) {
        State result;
        for (const auto &[name, mask] : a) {
            auto it = b.find(name);
            if (it != b.end()) result[name] = mask & it->second;
        }
        return result;
    }

    void Assignment(std::string_view t, State &state) const {
        const size_t eq = t.find(" = ");
        if (eq == std::string_view::npos) return;
        std::string lhs(Trim(t.substr(0, eq)));
        const size_t space = lhs.rfind(' ');
        if (space != std::string::npos) lhs.erase(0, space + 1); // declaracion
        const size_t dot = lhs.find('.');
        unsigned mask = 15;
        if (dot != std::string::npos) {
            mask = 0;
            for (char c : lhs.substr(dot + 1)) {
                const char *p = std::strchr("xyzw", c);
                if (!p) { state.clear(); return; }
                mask |= 1u << (p - "xyzw");
            }
            lhs.resize(dot);
        }
        std::string_view rhs = t.substr(eq + 3);
        if (!rhs.empty() && rhs.back() == ';') rhs.remove_suffix(1);
        state[lhs] = (state[lhs] & ~mask) | (Expression(rhs, state) ? mask : 0);
    }

    void Analyze(std::vector<Node> &nodes, State &state, bool uniformFlow = true) {
        for (size_t i = 0; i < nodes.size(); ++i) {
            Node &n = nodes[i];
            if (n.kind == Node::PredBlock) {
                n.uniform = uniformFlow && Expression(n.condition, state);
                const State before = state;
                State thenState = before, elseState = before;
                Analyze(n.children, thenState, n.uniform);
                if (n.keep && i + 2 < nodes.size() && Trim(nodes[i+1].line) == "else" && nodes[i+2].kind == Node::Group) {
                    Analyze(nodes[i+2].children, elseState, n.uniform);
                    if (!n.uniform) Invalidate(nodes[i+2], elseState);
                    i += 2;
                } else if (n.keep) {
                    // Forma no reconocida: ninguna prueba puede atravesarla.
                    elseState.clear();
                }
                state = n.uniform ? Merge(thenState, elseState) : Merge(before, Merge(thenState, elseState));
                // Una escritura en flujo divergente puede seleccionar valores
                // uniformes distintos por lane: invalidar todos sus destinos.
                if (!n.uniform) Invalidate(n, state);
            } else if (n.kind == Node::Group) {
                Analyze(n.children, state, uniformFlow);
            } else {
                const std::string t(Trim(n.line));
                if (t.substr(0, 5) == "clip(") {
                    n.uniform = uniformFlow && Expression(std::string_view(t).substr(5, t.size()-7), state);
                    if (!n.uniform) {
                        n.line.replace(n.line.find("clip("), t.size()-1,
                            "qkill = or(qkill, any((" + t.substr(5, t.size()-7) + ") < 0.0))");
                        deferredKills = true;
                    }
                } else if (t.substr(0, 4) == "if (") {
                    // Instrucciones predicadas en una linea (lod, break, return).
                    // No propagar sus escrituras como si fueran incondicionales.
                    state.clear();
                } else if (t.substr(0, 4) == "for " || t.substr(0, 6) == "while " || t.substr(0, 7) == "switch ") {
                    // Sin punto fijo para bucles: no aportar nuevas pruebas y
                    // conservar la transformacion conservadora anterior.
                    state.clear();
                    if (i + 1 < nodes.size() && nodes[i+1].kind == Node::Group) {
                        Analyze(nodes[++i].children, state, false);
                        state.clear();
                    }
                } else Assignment(t, state);
            }
        }
    }

    static void Invalidate(const Node &n, State &state) {
        const size_t eq = n.line.find(" = ");
        if (eq != std::string::npos) {
            std::string lhs(Trim(std::string_view(n.line).substr(0, eq)));
            lhs = lhs.substr(lhs.rfind(' ') == std::string::npos ? 0 : lhs.rfind(' ') + 1);
            const size_t dot = lhs.find('.');
            unsigned mask = 15;
            if (dot != std::string::npos) {
                mask = 0;
                for (char c : lhs.substr(dot+1)) {
                    const char *p = std::strchr("xyzw", c);
                    if (p) mask |= 1u << (p-"xyzw");
                }
                lhs.resize(dot);
            }
            state[lhs] &= ~mask;
        }
        for (const Node &c : n.children) Invalidate(c, state);
    }
};

struct Fetch {
    size_t start = 0, end = 0;
    std::string dimension;
    std::vector<std::string> args;
};

inline bool ParseFetch(const std::string &line, Fetch &f) {
    f.start = line.find("tfetch");
    if (f.start == std::string::npos) return false;
    const size_t open = line.find('(', f.start);
    if (open == std::string::npos) return false;
    const std::string name = line.substr(f.start, open - f.start);
    if (name != "tfetch2DBias" && name != "tfetch3DBias" && name != "tfetchCubeBias") return false;
    f.dimension = name.substr(6, name.size() - 10);
    size_t begin = open + 1;
    int depth = 0;
    for (size_t i = begin; i < line.size(); ++i) {
        if (line[i] == '(' || line[i] == '[') ++depth;
        if (line[i] == ')' && depth == 0) {
            f.args.emplace_back(Trim(std::string_view(line).substr(begin, i - begin)));
            f.end = i;
            return f.args.size() == 5;
        }
        if (line[i] == ')' || line[i] == ']') --depth;
        if (line[i] == ',' && depth == 0) {
            f.args.emplace_back(Trim(std::string_view(line).substr(begin, i - begin)));
            begin = i + 1;
        }
    }
    throw std::runtime_error("NFSMW quad LOD: fetch sin cierre");
}

inline bool HasFetch(const Node &n) {
    Fetch f;
    if (ParseFetch(n.line, f)) return true;
    for (const Node &c : n.children) if (HasFetch(c)) return true;
    return false;
}

// Analisis conservador por registro completo, no por componente. No mover una
// coordenada sobre ninguna escritura previa a un registro del que dependa.
inline std::unordered_set<std::string> Tokens(std::string_view s) {
    std::unordered_set<std::string> result;
    for (size_t i = 0; i < s.size();) {
        if (!std::isalpha(static_cast<unsigned char>(s[i])) && s[i] != '_') { ++i; continue; }
        const size_t begin = i++;
        while (i < s.size() && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '_')) ++i;
        result.emplace(s.substr(begin, i - begin));
    }
    return result;
}

struct Emitter {
    std::string out;
    size_t next = 0, grad = 0, unconditional = 0;

    // Primero planificar la region completa: si alguna coordenada aun no existe
    // en su entrada, convertir sus predicados a selects en lugar de anticiparla.
    bool CanHoist(const Node &n, std::unordered_set<std::string> &written) {
        if (n.keep) return false; // else: requiere conversion explicita adicional
        Fetch f;
        if (ParseFetch(n.line, f)) {
            std::string coord = f.args[2];
            if (f.dimension == "Cube") coord += " " + f.args[3];
            for (const auto &token : Tokens(coord)) if (written.count(token)) return false;
        }
        const size_t eq = n.line.find(" = ");
        if (eq != std::string::npos) {
            const std::string lhs(Trim(std::string_view(n.line).substr(0, eq)));
            // El swizzle no es una variable: r1.xy no escribe r2.xy.
            written.insert(lhs.substr(0, lhs.find('.')));
        }
        for (const Node &c : n.children) if (!CanHoist(c, written)) return false;
        return true;
    }

    void Hoist(Node &n, const std::string &indent, std::string &prefix) {
        Fetch f;
        if (ParseFetch(n.line, f)) {
            const std::string id = "qgrad" + std::to_string(++next);
            const std::string type = f.dimension == "2D" ? "float2" : "float3";
            // nfsmw-nx (2026-12-09): the cube's direction through the base's macro (its CubeMapData may be the
            // select-based form: RENUT_CUBE_DIRECTION, shader_common.h).
            const std::string coord = f.dimension == "Cube"
                ? "RENUT_CUBE_DIRECTION(" + f.args[3] + ", (" + f.args[2] + ").z)" : f.args[2];
            prefix += indent + "// NFSMW_QUAD_LOD grad\n";
            prefix += indent + "const " + type + " " + id + "x = ddx(" + coord + ");\n";
            prefix += indent + "const " + type + " " + id + "y = ddy(" + coord + ");\n";
            std::string call = "tfetch" + f.dimension + "Grad(";
            for (const auto &arg : f.args) call += arg + ", ";
            call += id + "x, " + id + "y";
            n.line.replace(f.start, f.end - f.start, call);
            ++grad;
        }
        for (Node &c : n.children) Hoist(c, indent, prefix);
    }

    void Converted(const Node &n, const std::string &outer) {
        const std::string indent = banjo_pred_select::IndentOf(n.line.empty() ? n.openLine : n.line);
        if (n.keep) throw std::runtime_error("NFSMW quad LOD: else no convertible");
        if (n.kind == Node::PredBlock) {
            const std::string active = "qactive" + std::to_string(++next);
            const std::string &pred = n.condition;
            out += indent + "{\n" + indent + "\tconst bool " + active + " = " +
                (outer.empty() ? pred : "and(" + outer + ", " + pred + ")") + ";\n";
            for (const Node &c : n.children) Converted(c, active);
            out += indent + "}\n";
        } else if (n.kind == Node::Group) {
            out += n.openLine + "\n";
            for (const Node &c : n.children) Converted(c, outer);
            out += n.closeLine + "\n";
        } else {
            const std::string t(Trim(n.line));
            if (t.empty() || t.substr(0, 2) == "//") { out += n.line + "\n"; return; }
            for (const std::string pred : {std::string("p0"), std::string("!p0")}) {
                const std::string prefix = "if (" + pred + ") lod = ";
                if (t.substr(0, prefix.size()) == prefix) {
                    Node assignment;
                    assignment.line = indent + t.substr(prefix.size() - 6);
                    Converted(assignment, "and(" + outer + ", " + pred + ")");
                    return;
                }
            }
            // clip no puede matar los lanes cuyo predicado original era falso.
            if (t.substr(0, 5) == "clip(" && t.substr(t.size() - 2) == ");") {
                out += indent + "clip(select(" + outer + ", " + t.substr(5, t.size() - 7) + ", 1.0));\n";
                return;
            }
            banjo_pred_select::Statement st;
            std::string checked = t;
            Fetch f;
            const bool fetch = ParseFetch(t, f);
            // Reutilizar la validacion de destinos y operaciones puras; permitir
            // exclusivamente este fetch de textura, sin efectos laterales.
            if (fetch) checked.replace(f.start, f.end - f.start + 1, "0.0");
            const size_t eq = t.find(" = ");
            const std::string lhs = t.substr(0, eq);
            if (lhs == "lod") checked.replace(0, 3, "ps");
            if (lhs == "qkill") checked.replace(0, 5, "p0");
            if (!banjo_pred_select::ParseStatement(checked, st))
                throw std::runtime_error("NFSMW quad LOD: instruccion no convertible: " + t);
            st.lhs = t.substr(0, eq);
            st.rhs = t.substr(eq + 3, t.size() - eq - 4);
            if (fetch) {
                const std::string value = "qfetch" + std::to_string(++next);
                out += indent + "// NFSMW_QUAD_LOD unconditional\n";
                out += indent + "const " + st.type + " " + value + " = " + st.rhs + ";\n";
                st.rhs = value;
                ++unconditional;
            }
            out += indent + st.lhs + " = select(" + outer + ", (" + st.type + ")(" + st.rhs + "), " + st.lhs + ");\n";
        }
    }

    void Emit(std::vector<Node> &nodes) {
        for (Node &n : nodes) {
            if (n.kind == Node::PredBlock && !n.uniform && HasFetch(n)) {
                std::unordered_set<std::string> written;
                if (CanHoist(n, written)) {
                    std::string prefix;
                    Hoist(n, banjo_pred_select::IndentOf(n.line), prefix);
                    out += prefix;
                } else {
                    Converted(n, "");
                    continue;
                }
            }
            if (n.kind == Node::Raw) out += n.line + "\n";
            else {
                if (n.kind == Node::PredBlock) out += n.line + "\n";
                out += n.openLine + "\n";
                Emit(n.children);
                out += n.closeLine + "\n";
            }
        }
    }
};

inline void Rewrite(std::string &hlsl, const std::unordered_set<std::string> &constants = {}) {
    const size_t main = hlsl.find("\nvoid main(");
    if (main == std::string::npos) throw std::runtime_error("NFSMW quad LOD: falta main");
    const size_t open = hlsl.find("\n{\n", main);
    if (open == std::string::npos) throw std::runtime_error("NFSMW quad LOD: falta cuerpo");
    const size_t start = open + 3;
    std::string body = hlsl.substr(start);
    // Un Kill divergente tambien deja sin vecinos las derivadas posteriores.
    // Los PS de NFSMW solo escriben sus salidas: conservar la condicion de kill
    // por lane, y posponer su efecto hasta despues del ultimo fetch.
    std::vector<std::string_view> lines;
    for (size_t at = 0; at < body.size();) {
        size_t end = body.find('\n', at);
        if (end == std::string::npos) end = body.size();
        lines.push_back(std::string_view(body).substr(at, end - at));
        at = end + 1;
    }
    std::vector<Node> nodes;
    size_t i = 0;
    ParseLevel(lines, i, nodes);
    Uniformity analysis;
    analysis.constants = constants;
    Uniformity::State state;
    analysis.Analyze(nodes, state);
    const bool kills = analysis.deferredKills;
    if (kills && (body.find("memExport(") != std::string::npos || body.find("Interlocked") != std::string::npos))
        throw std::runtime_error("NFSMW quad LOD: no posponer kill con efectos de memoria");
    Emitter e;
    if (kills) e.out = "\tbool qkill = false;\n";
    e.Emit(nodes);
    if (kills) {
        // NFSMW (07/11, build 282): el kill pospuesto va ANTES de cada return del cuerpo (el final de main ya
        // acaba en return; detrás era código muerto y DXC lo quitaba: la hierba dejaba de descartar).
        static constexpr std::string_view kKill = "clip(select(qkill, -1.0, 1.0)); ";
        size_t at = 0;
        size_t returns = 0;
        while ((at = e.out.find("return;", at)) != std::string::npos) {
            e.out.insert(at, kKill);
            at += kKill.size() + 7;
            ++returns;
        }
        if (!returns) {
            // Sin return: antes de la llave que cierra main.
            const size_t close = e.out.rfind('}');
            if (close == std::string::npos) throw std::runtime_error("NFSMW quad LOD: falta el cierre de main");
            e.out.insert(close, "\tclip(select(qkill, -1.0, 1.0));\n");
        }
    }
    hlsl.replace(start, std::string::npos, e.out);
}
} // namespace nfsmw_quad_lod
