// Port 1149 (the finding is nfsmw-nx's, StevensND and Deko3D-NFSMW's build 282, 2026-12-26; written anew): RENUT_RECOMP_QUAD_GRADIENTS
// in the translator's environment, off without it.
//
// A computed LOD comes from the coordinate's differences between the four pixels of a quad. On Xenos those are the registers of all
// four, whatever each pixel's predicate says. A host fetch inside a branch that only some of the quad take has no such promise: HLSL
// calls its derivatives undefined there (what a pixel outside the branch holds in the fetch's registers is the compiler's affair).
// The mip can then be wrong along the predicate's edges; over grass, where nearly every quad is an edge, that port's author saw it
// (Need for Speed: Most Wanted's median strips) and reports the console's picture with the gradients taken outside.
//
// The rule: a fetch inside branches that may split a quad, whose coordinate nothing between the outermost of them and the fetch
// writes, takes its differences ahead of that branch, where all four pixels are, and samples with them (SampleGrad; a bias b as
// differences times 2^b). No pixel's condition, order or write changes. A coordinate computed inside the branch, a fetch in a loop
// or a switch and anything this does not read with certainty stay as they are.
//   1: the fetches with a bias (what that game needed).  2: every fetch with a computed LOD.
// Off by default: another text, and other DKSH keys, for every pixel shader with such a fetch, and explicit gradients are more
// work for the texture unit (not timed). For a port whose picture shows it.
#pragma once

#include <atomic>
#include <cctype>
#include <cstdlib>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace renut_quad_gradients {

inline std::atomic<size_t> g_fetches{0};  // rewritten, for the build's line

inline int Mode() {
    static const int mode = [] {
        const char *v = std::getenv("RENUT_RECOMP_QUAD_GRADIENTS");
        return v && (v[0] == '1' || v[0] == '2') && !v[1] ? v[0] - '0' : 0;
    }();
    return mode;
}

inline std::string_view Trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}
inline bool IsWord(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// The names in s, swizzles and numbers left out.
inline std::vector<std::string> Names(std::string_view s) {
    std::vector<std::string> out;
    for (size_t i = 0; i < s.size();) {
        if (!IsWord(s[i])) {
            ++i;
            continue;
        }
        const size_t begin = i;
        while (i < s.size() && IsWord(s[i])) ++i;
        if (!std::isdigit(static_cast<unsigned char>(s[begin])) && (begin == 0 || s[begin - 1] != '.'))
            out.emplace_back(s.substr(begin, i - begin));
    }
    return out;
}

// A condition every pixel of a draw answers alike: the draw's booleans and nothing else.
inline bool Uniform(std::string_view condition) {
    for (const std::string &n : Names(condition))
        if (n.rfind("g_", 0) != 0 && n.rfind("SPEC_CONSTANT_", 0) != 0 && n != "BOOL_BIT" && n != "true" && n != "false")
            return false;
    return true;
}

// What a line may write: every name left of its last assignment. False: something it cannot tell (a call for its effect).
inline bool Writes(std::string_view t, std::set<std::string> &written) {
    size_t last = std::string_view::npos;
    for (size_t i = 0; i < t.size(); ++i) {
        if (t[i] == '=' && (i + 1 >= t.size() || t[i + 1] != '=') && (i == 0 || (t[i - 1] != '=' && t[i - 1] != '!' && t[i - 1] != '<' &&
                                                                               t[i - 1] != '>')))
            last = i;
    }
    if (last != std::string_view::npos) {
        for (std::string &n : Names(t.substr(0, last))) written.insert(std::move(n));
    }
    if (t.find("++") != std::string_view::npos || t.find("--") != std::string_view::npos)
        for (std::string &n : Names(t)) written.insert(std::move(n));
    if (t.find("cubeMapData") != std::string_view::npos && t.find("tfetchCube") == std::string_view::npos)
        written.insert("cubeMapData");  // the cube instruction's helper fills it in
    if (last != std::string_view::npos || t.empty() || t == "{" || t == "}" || t == "else" || t == "break;" || t == "return;" ||
        t.substr(0, 2) == "//" || t.substr(0, 1) == "#" || t.substr(0, 5) == "clip(" || t.back() == ')' || t.substr(0, 1) == "[" ||
        t.find('(') == std::string_view::npos)
        return true;
    if (t.substr(0, 4) == "if (" && (t.find(") break;") != std::string_view::npos || t.find(") return;") != std::string_view::npos))
        return true;
    return false;
}

struct Fetch {
    size_t begin = 0, end = 0;  // the call, its ')' included
    std::string dimension;      // 2D, 3D or Cube
    bool bias = false;
    std::vector<std::string> args;
};

// The next fetch with a computed LOD in the line from 'from' on.
inline bool Next(const std::string &line, size_t from, Fetch &f) {
    for (size_t at = line.find("tfetch", from); at != std::string::npos; at = line.find("tfetch", at + 6)) {
        if (at && IsWord(line[at - 1])) continue;
        const size_t open = line.find('(', at);
        if (open == std::string::npos) return false;
        std::string name = line.substr(at + 6, open - at - 6);
        f = Fetch{};
        f.begin = at;
        if (name.size() > 4 && name.compare(name.size() - 4, 4, "Bias") == 0) {
            f.bias = true;
            name.resize(name.size() - 4);
        }
        if (name != "2D" && name != "3D" && name != "Cube") continue;
        f.dimension = name;
        int depth = 0;
        size_t begin = open + 1;
        for (size_t i = begin; i < line.size(); ++i) {
            const char c = line[i];
            if (c == ')' && depth == 0) {
                f.args.emplace_back(Trim(std::string_view(line).substr(begin, i - begin)));
                f.end = i + 1;
                break;
            }
            if (c == '(' || c == '[') ++depth;
            if (c == ')' || c == ']') --depth;
            if (c == ',' && depth == 0) {
                f.args.emplace_back(Trim(std::string_view(line).substr(begin, i - begin)));
                begin = i + 1;
            }
        }
        if (f.end && f.args.size() == (f.bias ? 5u : 4u)) return true;
    }
    return false;
}

// hlsl: a pixel shader's whole text; the statements of its main are rewritten. How many fetches.
inline size_t Rewrite(std::string &hlsl, int mode) {
    if (mode <= 0) return 0;
    const size_t main = hlsl.find("\nvoid main(");
    const size_t open = main == std::string::npos ? main : hlsl.find("\n{\n", main);
    if (open == std::string::npos) return 0;
    const size_t start = open + 3;
    std::vector<std::string> lines;
    for (size_t at = start; at < hlsl.size();) {
        const size_t end = (std::min)(hlsl.find('\n', at), hlsl.size());
        lines.push_back(hlsl.substr(at, end - at));
        at = end + 1;
    }
    const bool ends = !hlsl.empty() && hlsl.back() == '\n';

    enum Kind { Plain, Split, Closed };  // braces alone or a uniform if; an if a quad may split at; a loop, a switch
    struct Block {
        Kind kind;
        size_t line;  // its if's (an else's too)
    };
    std::vector<Block> stack;
    std::vector<std::string> ahead(lines.size());  // new lines before a line
    std::vector<std::pair<size_t, std::string>> made;  // (the line, dimension and coordinate) -> its differences' name
    std::vector<std::string> names;
    Block closed{Plain, 0};
    size_t count = 0;

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string t(Trim(lines[i]));
        if (t == "{") {
            size_t before = i;
            while (before > 0 && Trim(lines[before - 1]).empty()) --before;
            const std::string head(before ? Trim(lines[before - 1]) : std::string_view());
            Block b{Plain, i};
            if (head.rfind("if (", 0) == 0 && head.back() == ')')
                b = {Uniform(std::string_view(head).substr(4, head.size() - 5)) ? Plain : Split, before - 1};
            else if (head == "else")
                b = closed;
            else if (!head.empty() && head.back() != ';' && head != "{" && head != "}" && head.rfind("//", 0) != 0)
                b.kind = Closed;
            stack.push_back(b);
            continue;
        }
        if (t.rfind("}", 0) == 0) {
            if (stack.empty()) break;  // main's own
            closed = stack.back();
            stack.pop_back();
            continue;
        }
        const Block *outer = nullptr;
        bool sure = true;
        for (const Block &b : stack) {
            sure = sure && b.kind != Closed;
            if (b.kind == Split && !outer) outer = &b;
        }
        if (!outer || !sure) continue;
        Fetch f;
        for (size_t from = 0; Next(lines[i], from, f);) {
            from = f.end;
            if (!f.bias && mode < 2) continue;
            const std::string coordinate = f.dimension == "Cube"
                                               ? "RENUT_CUBE_DIRECTION(" + f.args[3] + ", (" + f.args[2] + ").z)"
                                               : f.args[2];
            std::set<std::string> written;
            bool known = true;
            for (size_t k = outer->line; k < i && known; ++k) known = Writes(Trim(lines[k]), written);
            for (const std::string &n : Names(coordinate)) known = known && !written.count(n);
            // The differences go before the if: not where that is itself another's statement without braces.
            size_t before = outer->line;
            while (before > 0 && Trim(lines[before - 1]).empty()) --before;
            const std::string_view head = before ? Trim(lines[before - 1]) : std::string_view();
            if (!known || head == "else" || (!head.empty() && (head.back() == ')' || head.back() == ']'))) continue;
            const std::string key = f.dimension + coordinate;
            size_t at = 0;
            while (at < made.size() && !(made[at].first == outer->line && made[at].second == key)) ++at;
            if (at == made.size()) {
                made.emplace_back(outer->line, key);
                names.push_back("quadGrad" + std::to_string(made.size()));
                const std::string indent = lines[outer->line].substr(0, lines[outer->line].find_first_not_of(" \t"));
                const std::string type = f.dimension == "2D" ? "float2" : "float3";
                ahead[outer->line] += indent + "const " + type + " " + names[at] + "H = ddx(" + coordinate + ");\n" + indent +
                                      "const " + type + " " + names[at] + "V = ddy(" + coordinate + ");\n";
            }
            const std::string scale = f.bias ? " * exp2(" + f.args[4] + ")" : "";
            const std::string call = "tfetch" + f.dimension + "Grad(" + f.args[0] + ", " + f.args[1] + ", " + f.args[2] + ", " +
                                     f.args[3] + ", " + names[at] + "H" + scale + ", " + names[at] + "V" + scale + ")";
            lines[i].replace(f.begin, f.end - f.begin, call);
            from = f.begin + call.size();
            ++count;
        }
    }
    if (!count) return 0;
    std::string body;
    for (size_t i = 0; i < lines.size(); ++i) {
        body += ahead[i] + lines[i];
        if (i + 1 < lines.size() || ends) body += '\n';
    }
    hlsl.replace(start, std::string::npos, body);
    return count;
}

}  // namespace renut_quad_gradients
