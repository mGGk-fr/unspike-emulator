// patch_shadow.cpp - a C++ port of spike2-vpx's vpxshadow.py (MIT, (c) D.
// Vanderburgh, A. J. Bergh), for UnSpike: everything the maps UnSpike builds in
// use (spike2-vpx v0.5.1). A map asking for more (a generated test table's
// shooter) is refused, never half-patched.
//
// A SCRIPTED TRIBUTE has rules of its own written in VBScript and no ROM. The
// patch keeps that whole script as a "shadow game" - its physics, animations,
// mechanisms, sounds - and hands the ball to the SPIKE 2 game:
//
//   switches  every mapped object's event sub (`swLeftOutlane_Hit`) becomes
//             the bridge's, pulsing or holding the machine's switch 1000+id;
//             the table's own sub is renamed `_orig` (still called for the
//             map's `orig_keep`), and its feedback (DOF calls, the playfield
//             sounds it played) is carried into the bridge's sub
//   balls     a cvpmBallStack trough on the drain and one per saucer, kicked
//             by the machine's coils; the tribute's own ball creation and
//             launches are commented out (`neuter`)
//   lamps     every mapped light follows its LED (PadLampsInit /
//             PadUpdateLamps, an RGB insert in its colour); the tribute's
//             light shows stop
//   coils     SolCallback(n) for the map's solenoids, the flippers through
//             the table's own flipper subs
//   keys      Start, flippers, launch, coin and the coin door's service
//             buttons go to the machine, the rest to the table
//   objects   new Timers (PinMAMETimer, the test hook, the map's mechanisms),
//             the map's retrofit lights, triggers, ramps, drop-target looks
//             and other objects, cloned from the table's own; its item_fields
//             and round_lights change objects the table has
//
// The script is handled as bytes, as stored: only ASCII is matched and
// rewritten, any other byte passes through untouched.
#include "patch_shadow.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <tuple>

#include "batch_script.h"

namespace unspike::vpx {
namespace {

using std::string;
using Strs = std::vector<string>;
const auto RI = std::regex::icase | std::regex::ECMAScript;
constexpr auto CONT = std::regex_constants::match_continuous;
const char* const PROGID = "UnSpike.Controller";

// ---- text --------------------------------------------------------------------------
bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }
bool isword(char c) { return (uint8_t(c) < 128 && isalnum(uint8_t(c))) || c == '_'; }
string lower(string s) {
    for (auto& c : s) c = char(tolower(uint8_t(c)));
    return s;
}
string strip(const string& s) {
    size_t a = 0, b = s.size();
    while (a < b && is_ws(s[a])) a++;
    while (b > a && is_ws(s[b - 1])) b--;
    return s.substr(a, b - a);
}
string rstrip(const string& s) {
    size_t b = s.size();
    while (b > 0 && is_ws(s[b - 1])) b--;
    return s.substr(0, b);
}
size_t skip_ws(const string& s, size_t i) {
    while (i < s.size() && is_ws(s[i])) i++;
    return i;
}
// `w` (lower case) at s[i], any case
bool istarts(const string& s, size_t i, const char* w) {
    const size_t n = strlen(w);
    if (i + n > s.size()) return false;
    for (size_t k = 0; k < n; k++)
        if (tolower(uint8_t(s[i + k])) != w[k]) return false;
    return true;
}
// the word `w` at s[i]: `w\b`
bool word_at(const string& s, size_t i, const char* w) {
    return istarts(s, i, w) && (i + strlen(w) == s.size() || !isword(s[i + strlen(w)]));
}
// `kw1\s+kw2\b` at s[i]
bool words_at(const string& s, size_t i, const char* a, const char* b) {
    if (!istarts(s, i, a)) return false;
    i += strlen(a);
    if (i >= s.size() || !is_ws(s[i])) return false;
    return word_at(s, skip_ws(s, i), b);
}
// s ends with the word `w`: `\bw$`
bool ends_word(const string& s, const char* w) {
    const size_t n = strlen(w);
    return s.size() >= n && istarts(s, s.size() - n, w) && (s.size() == n || !isword(s[s.size() - n - 1]));
}
// where the first `\bw\b` is, npos if none
size_t find_word(const string& s, const char* w) {
    const size_t n = strlen(w);
    for (size_t i = 0; i + n <= s.size(); i++)
        if ((i == 0 || !isword(s[i - 1])) && word_at(s, i, w)) return i;
    return string::npos;
}
bool has_ci(const string& s, const string& lw) { return lower(s).find(lw) != string::npos; }
string fmt(const char* f, ...) {
    va_list ap;
    va_start(ap, f);
    const int n = vsnprintf(nullptr, 0, f, ap);
    va_end(ap);
    string out(size_t(std::max(n, 0)), '\0');
    va_start(ap, f);
    vsnprintf(out.data(), out.size() + 1, f, ap);
    va_end(ap);
    return out;
}
Strs split_lines(const string& s) {
    Strs out;
    size_t i = 0;
    for (;;) {
        const size_t j = s.find('\n', i);
        if (j == string::npos) { out.push_back(s.substr(i)); break; }
        out.push_back(s.substr(i, j - i));
        i = j + 1;
    }
    return out;
}
string join(const Strs& v, const string& sep) {
    string o;
    for (size_t k = 0; k < v.size(); k++) {
        if (k) o += sep;
        o += v[k];
    }
    return o;
}
string S(long long n) { return std::to_string(n); }
string vb(const string& s) {
    string o = "\"";
    for (char c : s) o += c == '"' ? string("\"\"") : string(1, c);
    return o + "\"";
}
// a JSON number as Python's str() writes it (an integral value as an int)
string py_num(double v) {
    if (v == double((long long)v) && v > -1e15 && v < 1e15) return S((long long)v);
    for (int p = 1; p <= 17; p++) {
        string s = fmt("%.*g", p, v);
        if (strtod(s.c_str(), nullptr) == v) return s;
    }
    return fmt("%.17g", v);
}
string vb_value(const json::Value& v) {
    return v.type == json::Value::Number ? py_num(v.num) : vb(v.type == json::Value::String ? v.str : "");
}
string rx_escape(const string& s) {
    string o;
    for (char c : s) {
        if (!isword(c)) o += '\\';
        o += c;
    }
    return o;
}
bool truthy(const json::Value* v, bool def) {
    if (!v) return def;
    switch (v->type) {
    case json::Value::Null: return false;
    case json::Value::Bool: return v->b;
    case json::Value::Number: return v->num != 0;
    case json::Value::String: return !v->str.empty();
    default: return v->size() > 0;
    }
}
// a map object's entries, its "_" note left out
std::vector<std::pair<string, const json::Value*>> entries(const json::Value& o) {
    std::vector<std::pair<string, const json::Value*>> out;
    for (auto& [k, v] : o.obj)
        if (k != "_") out.push_back({k, &v});
    return out;
}

// ---- VBScript lines ------------------------------------------------------------------
string code_of(const string& line) {  // a line without its comment
    bool q = false;
    for (size_t i = 0; i < line.size(); i++) {
        if (line[i] == '"') q = !q;
        else if (line[i] == '\'' && !q) return line.substr(0, i);
    }
    return line;
}
// a line's `:`-joined statements, quotes respected; the first comment ends the split
std::vector<std::pair<size_t, size_t>> statements(const string& line) {
    std::vector<std::pair<size_t, size_t>> spans;
    size_t start = 0;
    bool q = false;
    for (size_t i = 0; i < line.size(); i++) {
        const char ch = line[i];
        if (ch == '"') q = !q;
        else if (!q && ch == '\'') break;
        else if (!q && ch == ':' && !(i > 0 && line[i - 1] == ':')) {
            spans.push_back({start, i});
            start = i + 1;
        }
    }
    spans.push_back({start, line.size()});
    return spans;
}
Strs statement_texts(const string& line) {
    Strs out;
    for (auto [a, b] : statements(line)) out.push_back(line.substr(a, b - a));
    return out;
}
void split_comment(const string& line, string& code, string& sep, string& comment) {
    bool q = false;
    for (size_t i = 0; i < line.size(); i++) {
        if (line[i] == '"') q = !q;
        else if (line[i] == '\'' && !q) {
            code = line.substr(0, i);
            sep = "'";
            comment = line.substr(i + 1);
            return;
        }
    }
    code = line;
    sep.clear();
    comment.clear();
}
// the comma-separated arguments up to the closing paren, nesting kept
Strs call_args(const string& text) {
    Strs out;
    int depth = 0;
    bool q = false;
    string cur;
    for (char ch : text) {
        if (ch == '"') q = !q;
        else if (!q && ch == '(') depth++;
        else if (!q && ch == ')') {
            if (depth == 0) break;
            depth--;
        } else if (!q && ch == ',' && depth == 0) {
            out.push_back(strip(cur));
            cur.clear();
            continue;
        }
        cur += ch;
    }
    out.push_back(strip(cur));
    return out;
}
// `[Public |Private ]` at s[i]: past it
size_t past_scope(const string& s, size_t i) {
    for (const char* w : {"public", "private"})
        if (istarts(s, i, w) && i + strlen(w) < s.size() && is_ws(s[i + strlen(w)])) return skip_ws(s, i + strlen(w));
    return i;
}
// `^\s*(?:Public\s+|Private\s+)?(Sub|Function)\s+(\w+)`
bool proc_head(const string& s, string* kind, string* name, size_t* name_end = nullptr) {
    size_t i = past_scope(s, skip_ws(s, 0));
    const char* k = istarts(s, i, "sub") ? "sub" : istarts(s, i, "function") ? "function" : nullptr;
    if (!k) return false;
    i += strlen(k);
    if (i >= s.size() || !is_ws(s[i])) return false;
    i = skip_ws(s, i);
    size_t j = i;
    while (j < s.size() && isword(s[j])) j++;
    if (j == i) return false;
    if (kind) *kind = k;
    if (name) *name = s.substr(i, j - i);
    if (name_end) *name_end = j;
    return true;
}
// `\s*End\s+<kw>\b` at the start
bool end_of(const string& s, const char* kw) {
    const size_t i = skip_ws(s, 0);
    return words_at(s, i, "end", kw);
}
// SUB_RE: `^(\s*)(Public\s+|Private\s+)?Sub\s+(<name>)\s*(\([^)]*\))?(\s*'.*|\s*:.*)?$` on a right-stripped line
struct SubHead { size_t indent = 0, name_pos = 0; string args; };
bool sub_header(const string& l, const string& name, SubHead& h) {
    size_t i = skip_ws(l, 0);
    h.indent = i;
    i = past_scope(l, i);
    if (!istarts(l, i, "sub")) return false;
    i += 3;
    if (i >= l.size() || !is_ws(l[i])) return false;
    i = skip_ws(l, i);
    if (!istarts(l, i, lower(name).c_str())) return false;
    h.name_pos = i;
    i += name.size();
    size_t j = skip_ws(l, i);
    h.args.clear();
    if (j < l.size() && l[j] == '(') {
        const size_t k = l.find(')', j);
        if (k == string::npos) return false;
        h.args = l.substr(j, k - j + 1);
        j = skip_ws(l, k + 1);
    }
    return j == l.size() || l[j] == '\'' || l[j] == ':';
}

// ---- the table's subs ----------------------------------------------------------------
// the `End Sub` closing the Sub whose header is line i (i itself for a one-line Sub)
size_t sub_end(const Strs& lines, size_t i) {
    auto sp = statements(lines[i]);
    for (size_t k = 1; k < sp.size(); k++)
        if (end_of(lines[i].substr(sp[k].first, sp[k].second - sp[k].first), "sub")) return i;
    for (size_t k = i + 1; k < lines.size(); k++)
        if (end_of(lines[k], "sub")) return k;
    return i;
}
// `Me` -> obj in a line's code, quotes and the comment left alone
string me_to(const string& line, const string& obj) {
    string out;
    bool q = false;
    size_t i = 0;
    while (i < line.size()) {
        const char ch = line[i];
        if (ch == '"') q = !q;
        else if (!q && ch == '\'') {
            out += line.substr(i);
            break;
        } else if (!q && istarts(line, i, "me") && (i == 0 || !isword(line[i - 1])) &&
                   !(i + 2 < line.size() && isword(line[i + 2]))) {
            out += obj;
            i += 2;
            continue;
        }
        out += ch;
        i++;
    }
    return out;
}
// `Sub <name>` -> `Sub <name>_orig`, every definition of it: the renamed sub is no longer an
// event handler, so `Me` in it becomes the object, and it runs under On Error Resume Next (its
// rules are the shadow game's, which never got a Start)
bool rename_sub(Strs& lines, const string& name, Strs& rep) {
    std::vector<std::pair<size_t, SubHead>> found;
    for (size_t i = 0; i < lines.size(); i++) {
        SubHead h;
        if (has_ci(lines[i], lower(name)) && sub_header(rstrip(lines[i]), name, h)) found.push_back({i, h});
    }
    const size_t us = name.rfind('_');
    const string obj = us == string::npos ? "" : name.substr(0, us);
    for (auto it = found.rbegin(); it != found.rend(); ++it) {
        const size_t i = it->first;
        const string written = rstrip(lines[i]).substr(it->second.name_pos, name.size());
        lines[i].replace(lines[i].find(written), written.size(), name + "_orig");
        const size_t end = sub_end(lines, i);
        if (!obj.empty())
            for (size_t k = i; k <= end; k++) lines[k] = me_to(lines[k], obj);
        if (end == i) {  // one line: `Sub x_Hit : a : b : End Sub`
            string kind, nm;
            size_t h = 0;
            proc_head(lines[i], &kind, &nm, &h);
            const size_t j = skip_ws(lines[i], h);
            if (j < lines[i].size() && lines[i][j] == '(') {
                const size_t k = lines[i].find(')', j);
                if (k != string::npos) h = k + 1;
            }
            lines[i].insert(h, " : On Error Resume Next");
        } else {
            lines.insert(lines.begin() + long(i) + 1, rstrip(lines[i]).substr(0, it->second.indent) +
                                                          "\tOn Error Resume Next   ' UnSpike: the shadow game's rules never stop the table");
        }
    }
    if (!found.empty())
        rep.push_back("renamed Sub " + name + " -> " + name + "_orig" +
                      (found.size() > 1 ? fmt(" (%zu definitions)", found.size()) : ""));
    return !found.empty();
}
bool has_sub(const Strs& lines, const string& name) {
    for (auto& l : lines) {
        string kind, nm;
        if (proc_head(l, &kind, &nm) && lower(nm) == lower(name)) return true;
    }
    return false;
}
// `Sub <name>` -> `_orig`, so the bridge can stand an empty Sub of the same shape in its place;
// returns its argument list, false if absent
bool quiet_sub(Strs& lines, const string& name, string& args, Strs& rep) {
    for (auto& line : lines) {
        SubHead h;
        if (!has_ci(line, lower(name)) || !sub_header(rstrip(line), name, h)) continue;
        const string written = rstrip(line).substr(h.name_pos, name.size());
        line.replace(line.find(written), written.size(), name + "_orig");
        rep.push_back("quieted Sub " + name + " (the machine runs that now)");
        args = h.args.empty() ? "()" : h.args;
        return true;
    }
    rep.push_back("WARNING: quiet_subs names " + name + ", which the script has no Sub for");
    return false;
}
struct Proc { string name; size_t a, b; };
std::vector<Proc> procs_of(const Strs& lines) {
    std::vector<Proc> out;
    size_t i = 0;
    while (i < lines.size()) {
        string kind, name;
        if (!proc_head(lines[i], &kind, &name)) { i++; continue; }
        size_t end = i;
        bool one = false;
        auto sp = statements(lines[i]);
        for (size_t k = 1; k < sp.size() && !one; k++)
            one = end_of(lines[i].substr(sp[k].first, sp[k].second - sp[k].first), kind.c_str());
        if (!one)
            for (size_t k = i + 1; k < lines.size(); k++)
                if (end_of(lines[k], kind.c_str())) { end = k; break; }
        out.push_back({name, i, end});
        i = end + 1;
    }
    return out;
}

// synthetic Start presses in the named handlers -> one whole switch pulse
void pulse_scripted_start(Strs& lines, const json::Value& m, Strs& rep) {
    std::set<string> names;
    for (auto& n : m["pulse_start_subs"].arr) names.insert(lower(n.str));
    if (names.empty()) return;
    auto press = [](const string& l) {  // [ \t]*Table1_KeyDown[ \t]*\([ \t]*StartGameKey[ \t]*\)[ \t]*\r?
        size_t i = 0;
        auto sp = [&] { while (i < l.size() && (l[i] == ' ' || l[i] == '\t')) i++; };
        sp();
        if (!istarts(l, i, "table1_keydown")) return false;
        i += 14;
        sp();
        if (i >= l.size() || l[i] != '(') return false;
        i++;
        sp();
        if (!istarts(l, i, "startgamekey")) return false;
        i += 12;
        sp();
        if (i >= l.size() || l[i] != ')') return false;
        i++;
        sp();
        if (i < l.size() && l[i] == '\r') i++;
        return i == l.size();
    };
    const string pulse = "vpmTimer.PulseSw " + S(m["cabinet"]["start"].i());
    auto procs = procs_of(lines);
    for (auto it = procs.rbegin(); it != procs.rend(); ++it) {
        if (!names.count(lower(it->name))) continue;
        Strs body;
        int count = 0;
        for (size_t k = it->a + 1; k < it->b; k++) {
            if (press(lines[k])) {
                if (k > it->a + 1 && press(lines[k - 1])) continue;  // the run's first line stands for it
                size_t ind = 0;
                while (ind < lines[k].size() && (lines[k][ind] == ' ' || lines[k][ind] == '\t')) ind++;
                body.push_back(lines[k].substr(0, ind) + pulse);
                count++;
            } else {
                body.push_back(lines[k]);
            }
        }
        if (count) {
            lines.erase(lines.begin() + long(it->a) + 1, lines.begin() + long(it->b));
            lines.insert(lines.begin() + long(it->a) + 1, body.begin(), body.end());
            rep.push_back("balanced scripted Start in " + it->name);
        }
    }
}

// module variables only a quieted Sub ever `Set`, which code still running walks with
// `For Each`: they start as an empty list (vpxshadow.py PAD-1102)
Strs empty_walks(const Strs& lines, const std::vector<std::pair<string, string>>& quiet, Strs& rep) {
    static const std::regex dim_re(R"(^\s*(?:Dim|Public|Private)\s+(?!Sub\b|Function\b|Const\b|Property\b)([^\n]+)$)", RI);  // [^\n]: Python's `.`, which takes a CRLF script's \r
    static const std::regex set_re(R"(\bSet\s+(\w+)\s*=)", RI);
    static const std::regex each_re(R"(\bFor\s+Each\s+\w+\s+In\s+(\w+)\s*$)", RI);
    static const std::regex paren_re(R"(\([^)]*\))");
    auto procs = procs_of(lines);
    std::vector<bool> in_proc(lines.size(), false);
    for (auto& p : procs)
        for (size_t k = p.a; k <= p.b; k++) in_proc[k] = true;
    std::set<string> module;
    for (size_t i = 0; i < lines.size(); i++) {
        if (in_proc[i]) continue;
        for (auto& st : statement_texts(lines[i])) {
            const string c = code_of(st);
            const string lc = lower(c);
            if (lc.find("dim") == string::npos && lc.find("public") == string::npos && lc.find("private") == string::npos) continue;
            std::smatch d;
            if (!std::regex_search(c, d, dim_re)) continue;
            string list = d[1].str();
            size_t a = 0;
            for (;;) {
                const size_t b = list.find(',', a);
                module.insert(lower(strip(std::regex_replace(list.substr(a, b == string::npos ? string::npos : b - a), paren_re, ""))));
                if (b == string::npos) break;
                a = b + 1;
            }
        }
    }
    std::set<string> dead;
    for (auto& [n, a] : quiet) dead.insert(lower(n) + "_orig");
    std::map<string, std::pair<string, string>> set_dead;
    std::set<string> set_live;
    std::map<string, std::set<string>> walked;
    std::vector<Proc> all = procs;
    for (size_t i = 0; i < lines.size(); i++)
        if (!in_proc[i]) all.push_back({"", i, i});
    for (auto& p : all) {
        const bool is_dead = dead.count(lower(p.name)) > 0;
        for (size_t k = p.a; k <= p.b; k++)
            for (auto& st : statement_texts(lines[k])) {
                const string s = strip(code_of(st));
                const string ls = lower(s);
                if (ls.find("set") != string::npos)
                    for (auto it = std::sregex_iterator(s.begin(), s.end(), set_re); it != std::sregex_iterator(); ++it) {
                        const string v = (*it)[1].str();
                        if (is_dead) set_dead.emplace(lower(v), std::make_pair(v, p.name.substr(0, p.name.size() - 5)));
                        else set_live.insert(lower(v));
                    }
                std::smatch f;
                if (!is_dead && ls.find("each") != string::npos && std::regex_search(s, f, each_re))
                    walked[lower(f[1].str())].insert(p.name.empty() ? "the script" : p.name);
            }
    }
    Strs out;
    for (auto& [v, vb_] : set_dead) {
        if (set_live.count(v) || !walked.count(v) || !module.count(v)) continue;
        const auto& subs = walked[v];
        Strs sv(subs.begin(), subs.end());
        rep.push_back(vb_.first + " starts as an empty list: only the quieted " + vb_.second + " set it, and " + join(sv, ", ") +
                      " still walk" + (sv.size() == 1 ? "s" : "") + " it");
        out.push_back(vb_.first);
    }
    return out;
}

// every line that creates or launches a ball, commented out (one sharing its line with other
// statements is guarded with `If False Then` instead)
void neuter(Strs& lines, const json::Value& patterns, Strs& rep) {
    int n = 0;
    for (auto& line : lines) {
        const string s = strip(line);
        if (!s.empty() && s[0] == '\'') continue;
        for (auto& pv : patterns.arr) {
            const string p = lower(pv.str);
            if (lower(s).find(p) == string::npos) continue;
            auto spans = statements(line);
            if (spans.size() == 1) {
                const size_t ind = skip_ws(line, 0);
                line.insert(ind, "'UnSpike neutered: ");
            } else {
                Strs parts;
                for (auto [a, b] : spans) {
                    string seg = line.substr(a, b - a);
                    if (lower(seg).find(p) != string::npos && !istarts(lower(strip(seg)), 0, "if ")) {
                        const size_t lead = skip_ws(seg, 0);
                        seg.insert(lead, "If False Then ");
                    }
                    parts.push_back(seg);
                }
                line = join(parts, ":") + line.substr(spans.back().second);
            }
            n++;
            break;
        }
    }
    rep.push_back(fmt("neutered %d line(s) that created or launched balls", n));
}

// the tribute's B2S calls (DOF, its backglass) keep reaching B2S.Server once `Controller` is UnSpike's
void route_b2s(Strs& lines, Strs& rep) {
    static const std::regex b2s_re(R"(\bController\.B2S)", RI);
    static const std::regex cvbs_re(R"x(ExecuteGlobal\s+(GetTextFile\s*\(\s*"controller\.vbs"\s*\)))x", RI);
    int n = 0, loads = 0;
    for (auto& line : lines) {
        const string l = lower(line);
        if (l.find("controller.b2s") != string::npos) {
            for (auto it = std::sregex_iterator(line.begin(), line.end(), b2s_re); it != std::sregex_iterator(); ++it) n++;
            line = std::regex_replace(line, b2s_re, "PadB2SCtl.B2S");
        }
        if (l.find("controller.vbs") != string::npos) {
            for (auto it = std::sregex_iterator(line.begin(), line.end(), cvbs_re); it != std::sregex_iterator(); ++it) loads++;
            line = std::regex_replace(line, cvbs_re, "ExecuteGlobal PadB2SText($1)");
        }
    }
    if (n || loads)
        rep.push_back(fmt("B2S/DOF kept on the B2S server: %d call(s) in the script%s", n, loads ? ", and controller.vbs's" : ""));
}

// a tribute that starts B2S.Server (LoadEM) only on some of its settings gets PadLoadEM, run
// before its own init; true when it did
bool early_b2s(Strs& lines, Strs& rep) {
    static const std::regex loadem_re(R"(\bLoadEM\b)", RI);
    int depth = 0;
    bool conditional = false;
    std::vector<size_t> calls;
    for (size_t i = 0; i < lines.size(); i++) {
        const string code = strip(code_of(lines[i]));
        if (code.empty()) continue;
        string kind, nm;
        const bool head = proc_head(code, &kind, &nm);
        if (head && lower(nm) == "loadem" && kind == "sub") continue;
        {  // ^(?:Public\s+|Private\s+)?(?:Sub|Function)\b
            const size_t j = past_scope(code, 0);
            if (word_at(code, j, "sub") || word_at(code, j, "function")) depth = 0;
        }
        if (lower(code).find("loadem") != string::npos && std::regex_search(code, loadem_re)) {
            calls.push_back(i);
            if (depth > 0 || word_at(code, 0, "if")) conditional = true;
        }
        if (words_at(code, 0, "end", "if") || words_at(code, 0, "end", "select")) {
            depth = std::max(0, depth - 1);
        } else if ((word_at(code, 0, "if") && ends_word(code, "then") && code.size() >= 6) ||
                   (istarts(code, 0, "select") && code.size() > 6 && is_ws(code[6]) && word_at(code, skip_ws(code, 6), "case"))) {
            depth++;
        }
    }
    if (!conditional) return false;
    for (size_t i : calls) {
        const string code = code_of(lines[i]);
        lines[i] = std::regex_replace(code, loadem_re, "PadLoadEM") + lines[i].substr(code.size());
    }
    rep.push_back(fmt("B2S/DOF: the table starts B2S.Server only on some of its settings; the bridge starts it "
                      "before the table's init (%zu call(s) made PadLoadEM)", calls.size()));
    return true;
}

// the map's `b2s_name`: the name DOF looks the table up by
void rename_game(Strs& lines, const string& name, Strs& rep) {
    static const std::regex re(R"x(^(\s*(?:Const\s+)?cGameName\s*=\s*)"[^"]*")x", RI);
    for (auto& line : lines) {
        std::smatch mo;
        if (lower(line).find("cgamename") == string::npos || !std::regex_search(line, mo, re, CONT)) continue;
        line = mo[1].str() + vb(name) + line.substr(size_t(mo.length(0)));
        rep.push_back("B2S/DOF game name is " + name);
        return;
    }
}

// a tribute's own lamp loop (`chglamp = Controller.ChangedLamps`) would take the changes
// PadUpdateLamps waits for: its reads answer Empty
void own_lamp_reads(Strs& lines, Strs& rep) {
    static const std::regex re(R"(\bController\.ChangedLamps\b)", RI);
    int n = 0;
    for (auto& line : lines) {
        if (lower(line).find("controller.changedlamps") == string::npos) continue;
        string code, sep, comment;
        split_comment(line, code, sep, comment);
        int k = 0;
        for (auto it = std::sregex_iterator(code.begin(), code.end(), re); it != std::sregex_iterator(); ++it) k++;
        if (k) {
            line = std::regex_replace(code, re, "Empty") + sep + comment;
            n += k;
        }
    }
    if (n) rep.push_back(fmt("the table's own %d read(s) of Controller.ChangedLamps answer Empty (the bridge reads it)", n));
}

// the table's SetLightColor gives a light the same Color as its ColorFull (most of >= 3 pairs)
bool full_colour_lights(const string& script) {
    static const std::regex colour_re(R"(\.(color|colorfull)\s*=\s*RGB\s*\(([^)]*)\))", RI);
    const Strs lines = split_lines(script);
    string body;
    for (size_t i = 0; i < lines.size(); i++) {
        // ^[ \t]*(?:public[ \t]+|private[ \t]+)?sub[ \t]+SetLightColor(?:Timed)?\b
        const string& l = lines[i];
        size_t j = 0;
        while (j < l.size() && (l[j] == ' ' || l[j] == '\t')) j++;
        for (const char* w : {"public", "private"})
            if (istarts(l, j, w) && j + strlen(w) < l.size() && (l[j + strlen(w)] == ' ' || l[j + strlen(w)] == '\t')) {
                j += strlen(w);
                while (j < l.size() && (l[j] == ' ' || l[j] == '\t')) j++;
                break;
            }
        if (!istarts(l, j, "sub") || j + 3 >= l.size() || (l[j + 3] != ' ' && l[j + 3] != '\t')) continue;
        j += 3;
        while (j < l.size() && (l[j] == ' ' || l[j] == '\t')) j++;
        if (!word_at(l, j, "setlightcolor") && !word_at(l, j, "setlightcolortimed")) continue;
        body += l.substr(i ? 0 : 0) + "\n";
        size_t k = i + 1;
        for (; k < lines.size(); k++) {
            const string& e = lines[k];
            size_t t = 0;
            while (t < e.size() && (e[t] == ' ' || e[t] == '\t')) t++;
            if (istarts(e, t, "end") && t + 3 < e.size() && (e[t + 3] == ' ' || e[t + 3] == '\t')) {
                size_t u = t + 3;
                while (u < e.size() && (e[u] == ' ' || e[u] == '\t')) u++;
                if (istarts(e, u, "sub")) { body += e.substr(0, u + 3); break; }
            }
            body += e + "\n";
        }
        i = k;
    }
    std::vector<bool> pairs;
    string colour;
    bool have = false;
    for (auto it = std::sregex_iterator(body.begin(), body.end(), colour_re); it != std::sregex_iterator(); ++it) {
        string args;
        for (char c : (*it)[2].str())
            if (!is_ws(c)) args += c;
        if (lower((*it)[1].str()) == "color") {
            colour = args;
            have = true;
        } else if (have) {
            pairs.push_back(colour == args);
            have = false;
        }
    }
    const size_t same = size_t(std::count(pairs.begin(), pairs.end(), true));
    return pairs.size() >= 3 && same * 5 >= pairs.size() * 4;
}

// ---- PinUP Player: a class with every method the script calls, doing nothing --------
std::pair<size_t, size_t> paren_span(const string& t, size_t start, bool& ok) {
    int depth = 0;
    bool q = false;
    for (size_t i = start; i < t.size(); i++) {
        const char ch = t[i];
        if (ch == '"') q = !q;
        else if (!q) {
            if (ch == '(') depth++;
            else if (ch == ')' && --depth == 0) { ok = true; return {start, i}; }
        }
    }
    ok = false;
    return {0, 0};
}
int argcount(const string& rest) {
    int depth = 0, n = 0;
    bool q = false, seen = false;
    for (char ch : rest) {
        if (ch == '"') q = !q;
        else if (!q) {
            if (ch == '(' || ch == '[' || ch == '{') depth++;
            else if (ch == ')' || ch == ']' || ch == '}') depth--;
            else if (ch == ',' && depth == 0) n++;
            else if (ch == '\'') break;
            else if (ch == ':' && depth == 0) break;
        }
        if (!is_ws(ch)) seen = true;
    }
    return seen ? n + 1 : 0;
}
bool resuming(const Strs& lines, size_t i) {
    for (size_t j = i; j-- > 0;) {
        const string s = lower(strip(lines[j]));
        string kind, nm;
        if (proc_head(s, &kind, &nm)) return false;
        if (istarts(s, 0, "on error resume next")) return true;
        if (istarts(s, 0, "on error goto 0")) return false;
    }
    return false;
}
string pup_stub(Strs& lines, Strs& rep, bool force) {
    static const std::regex call_re(R"(\bPuPlayer\.(\w+)\s*)", RI);
    static const std::regex make_re(R"x(Set\s+PuPlayer\s*=\s*CreateObject\("PinUpPlayer\.PinDisplay"\))x", RI);
    std::vector<std::pair<string, std::vector<std::pair<int, int>>>> counts;  // method (lower) -> [(args, times)]
    std::map<string, string> spelling;
    for (auto& line : lines) {
        const string s = strip(line);
        if ((!s.empty() && s[0] == '\'') || lower(s).find("puplayer") == string::npos) continue;
        for (auto it = std::sregex_iterator(s.begin(), s.end(), call_re); it != std::sregex_iterator(); ++it) {
            const string meth = (*it)[1].str();
            const string rest = s.substr(size_t(it->position(0) + it->length(0)));
            int n;
            if (!rest.empty() && rest[0] == '(') {
                bool ok;
                auto sp = paren_span(rest, 0, ok);
                n = argcount(ok ? rest.substr(1, sp.second - 1) : rest.substr(1));
            } else if (!rest.empty() && rest[0] == '=') {
                continue;
            } else {
                n = argcount(rest);
            }
            const string ml = lower(meth);
            auto c = std::find_if(counts.begin(), counts.end(), [&](auto& e) { return e.first == ml; });
            if (c == counts.end()) {
                counts.push_back({ml, {}});
                c = counts.end() - 1;
            }
            auto k = std::find_if(c->second.begin(), c->second.end(), [&](auto& e) { return e.first == n; });
            if (k == c->second.end()) c->second.push_back({n, 1});
            else k->second++;
            spelling.emplace(ml, meth);
        }
    }
    int made = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        const string& line = lines[i];
        if (!line.empty() && strip(line).rfind('\'', 0) == 0) continue;
        if (lower(line).find("puplayer") == string::npos || !std::regex_search(line, make_re)) continue;
        if (force) {
            lines[i] = std::regex_replace(line, make_re, "Set PuPlayer = New PadNoPuP");
        } else {
            const size_t ind = skip_ws(line, 0);
            const string in = line.substr(0, std::min(ind, line.size()));
            string w = in + "On Error Resume Next\n" + (line.size() && line.back() == '\r' ? line.substr(0, line.size() - 1) : line) +
                       "\n" + in + "If Err Then Err.Clear : Set PuPlayer = New PadNoPuP : End If   ' UnSpike: no PinUP Player here";
            if (!resuming(lines, i)) w += "\n" + in + "On Error Goto 0";
            lines[i] = w;
        }
        made++;
    }
    if (made)
        rep.push_back(fmt("PuP %s at %d place(s) (PadNoPuP stands in, %zu methods)", force ? "disabled" : "made optional", made,
                          counts.size()));
    Strs out = {"", "'---- UnSpike: PinUP Player's shape, for a machine without it", "Class PadNoPuP"};
    for (auto it = counts.begin(); it != counts.end();) {
        if (it->first == "getroot") {  // a read: PinUP's folder, a string
            const string& sp = spelling[it->first];
            out.push_back("\tPublic Function " + sp + "() : " + sp + " = \"\" : End Function");
            it = counts.erase(it);
        } else {
            ++it;
        }
    }
    std::sort(counts.begin(), counts.end(), [](auto& a, auto& b) { return a.first < b.first; });
    for (auto& [meth, cs] : counts) {
        auto best = cs.begin();
        for (auto k = cs.begin(); k != cs.end(); ++k)
            if (k->second > best->second) best = k;
        const int n = best->first;
        if (cs.size() > 1) {
            std::vector<int> ns;
            for (auto& [a, t] : cs) ns.push_back(a);
            std::sort(ns.begin(), ns.end());
            string l;
            for (int a : ns) l += (l.empty() ? "" : ", ") + S(a);
            rep.push_back("WARNING: PuPlayer." + meth + " is called with [" + l + "] arguments; the stub takes " + S(n));
        }
        string args;
        for (int k = 0; k < n; k++) args += (k ? ", a" : "a") + S(k);
        out.push_back("\tPublic Sub " + spelling[meth] + "(" + args + ") : End Sub");
    }
    out.push_back("End Class");
    out.push_back("");
    return join(out, "\n");
}

// ---- FlexDMD / UltraDMD: a null object with every member the script uses ---------------
// what a null object answers where a value matters: the library's version a table checks
const char* dmd_value(const string& name) {
    if (name == "getmajorversion") return "1";
    if (name == "getminorversion") return "9";
    if (name == "isrendering") return "False";
    return nullptr;
}
string lstrip(const string& s) { return s.substr(std::min(skip_ws(s, 0), s.size())); }
// vpxshadow.py's _optional: line i's CreateObject, with `fallback` run when it fails
void make_optional(Strs& lines, size_t i, const string& fallback, const string& note) {
    const string line = lines[i];
    const string ind = line.substr(0, skip_ws(line, 0));
    string w = ind + "On Error Resume Next\n" + (!line.empty() && line.back() == '\r' ? line.substr(0, line.size() - 1) : line) +
               "\n" + ind + "If Err Then Err.Clear : " + fallback + " : End If   ' UnSpike: " + note;
    if (!resuming(lines, i)) w += "\n" + ind + "On Error Goto 0";
    lines[i] = w;
}
// FlexDMD (a DMD library, a separate install) is the whole display of some tributes. Behind
// an UnSpike table the machine's own display is the game's, so it becomes a null object: a
// class with every member the script uses on it or on anything made from it. A property
// takes anything and reads back Empty, a method does nothing and gives back another null
// object. A method called with two argument counts takes the most, the shorter calls padded
// with 0; a name both assigned and called with arguments has its assignments renamed name_set.
string flexdmd_stub(Strs& lines, Strs& rep, const string& progid, const string& cls, const string& label) {
    const std::regex made_re("Set\\s+(\\w+)\\s*=\\s*CreateObject\\(\"" + rx_escape(progid) + "\"\\)", RI);
    static const std::regex set_re(R"(Set\s+(\w+)\s*=)", RI);
    std::vector<size_t> made;
    for (size_t i = 0; i < lines.size(); i++)
        if (std::regex_search(lines[i], made_re) && lstrip(lines[i]).rfind('\'', 0) != 0) made.push_back(i);
    if (made.empty()) return "";
    std::set<string> objs;
    for (size_t i : made) {
        std::smatch mo;
        std::regex_search(lines[i], mo, set_re);
        objs.insert(lower(mo[1].str()));
    }
    static const std::regex from_re(R"(\s*Set\s+(\w+)\s*=\s*(\w+)\.)", RI);
    for (bool grew = true; grew;) {
        grew = false;
        for (auto& ln : lines) {
            const string c = code_of(ln);
            std::smatch mo;
            if (std::regex_search(c, mo, from_re, CONT) && objs.count(lower(mo[2].str())) && !objs.count(lower(mo[1].str()))) {
                objs.insert(lower(mo[1].str()));
                grew = true;
            }
        }
    }
    const string alts = join(Strs(objs.begin(), objs.end()), "|");
    const std::regex use("\\b(" + alts + ")\\.", RI);
    const std::regex withobj("(" + alts + ")(\\.|\\s*$)", RI);
    static const std::regex member(R"((\w+))");
    std::set<string> lets, objects;
    std::map<string, std::set<int>> calls;
    std::map<string, string> spelling;
    struct Site { size_t line, at; string name; int n; bool paren; };
    std::vector<Site> sites;
    // `With FlexDMD` / `With scene.GetImage(x)`: the block's bare .Member lines are the object's
    std::vector<bool> with_stack, in_with(lines.size(), false);
    static const std::regex with_re(R"(With\s+(\S.*)$)", RI), endwith_re(R"(End\s+With\b)", RI);
    for (size_t i = 0; i < lines.size(); i++) {
        const string code = strip(code_of(lines[i]));
        std::smatch mw;
        if (std::regex_search(code, mw, with_re, CONT)) {
            const string w = strip(mw[1].str());
            with_stack.push_back(std::regex_search(w, withobj, CONT));
        } else if (std::regex_search(code, endwith_re, CONT)) {
            if (!with_stack.empty()) with_stack.pop_back();
        } else if (!with_stack.empty() && with_stack.back()) {
            in_with[i] = true;
        }
    }
    // a bare `.Member` at a statement's start or after Then / Else
    auto bare = [](const string& seg) {
        std::vector<std::pair<size_t, size_t>> out;
        auto after_kw = [&](size_t p, const char* kw) {
            return p >= 5 && istarts(seg, p - 5, kw) && (p == 5 || !isword(seg[p - 6]));
        };
        for (size_t p = 0; p < seg.size();) {
            if (p == 0 || after_kw(p, "then ") || after_kw(p, "else ")) {
                const size_t q = skip_ws(seg, p);
                if (q + 1 < seg.size() && seg[q] == '.' && isword(seg[q + 1])) {
                    out.push_back({p, q + 1});
                    p = q + 1;
                    continue;
                }
            }
            p++;
        }
        return out;
    };
    static const std::regex then_end(R"(\b(Then|Else)$)", RI), set_lead(R"(Set\s)", RI), assign(R"(\s*=(?!=))"),
        open_paren(R"(\s*\()");
    for (size_t i = 0; i < lines.size(); i++) {
        const string code = code_of(lines[i]);
        for (auto [a, b] : statements(code)) {
            const string seg = code.substr(a, b - a);
            std::vector<std::pair<size_t, size_t>> starts;
            for (auto it = std::sregex_iterator(seg.begin(), seg.end(), use); it != std::sregex_iterator(); ++it)
                starts.push_back({size_t(it->position(0)), size_t(it->position(0) + it->length(0))});
            if (in_with[i])
                for (auto& s : bare(seg)) starts.push_back(s);
            std::sort(starts.begin(), starts.end());
            for (auto [st, pos] : starts) {
                string lead = strip(seg.substr(0, st));
                if (std::regex_search(lead, then_end)) lead.clear();
                const bool is_set = std::regex_search(lead, set_lead, CONT);
                for (;;) {
                    std::smatch mm;
                    const string rest = seg.substr(pos);
                    if (!std::regex_search(rest, mm, member, CONT)) break;
                    const string name = lower(mm[1].str());
                    spelling.emplace(name, mm[1].str());
                    pos += size_t(mm.length(0));
                    const string after = seg.substr(pos);
                    if (std::regex_search(after, open_paren, CONT)) {
                        const size_t at = pos + after.find('(');
                        bool ok;
                        const auto span = paren_span(seg, at, ok);
                        if (!ok) {
                            calls[name];
                            break;
                        }
                        const string tail = strip(seg.substr(span.second + 1));
                        if (lead.empty() && !tail.empty() && tail[0] != '.' && tail[0] != ':') {
                            const int n = argcount(strip(after));
                            calls[name].insert(n);
                            sites.push_back({i, a, name, n, false});
                            objects.insert(name);
                            break;
                        }
                        const int n = argcount(seg.substr(span.first + 1, span.second - span.first - 1));
                        calls[name].insert(n);
                        sites.push_back({i, a, name, n, true});
                        pos = span.second + 1;
                        if (pos < seg.size() && seg[pos] == '.') {
                            objects.insert(name);
                            pos++;
                            continue;
                        }
                        if (is_set || lead.empty()) objects.insert(name);
                        break;
                    }
                    const string sa = strip(after);
                    if (std::regex_search(after, assign, CONT) && lead.empty()) {
                        lets.insert(name);
                    } else if (!after.empty() && after[0] == '.') {
                        calls[name].insert(0);
                        objects.insert(name);
                        pos++;
                        continue;
                    } else if (lead.empty() && !sa.empty() && !strchr("=),&+-*/<>:", sa[0])) {
                        const int n = argcount(sa);
                        calls[name].insert(n);
                        sites.push_back({i, a, name, n, false});
                        objects.insert(name);
                    } else {
                        calls[name].insert(0);
                        if (is_set || lead.empty()) objects.insert(name);
                    }
                    break;
                }
            }
        }
    }
    // a name assigned AND called with arguments: its assignments become name_set
    std::set<string> both;
    for (auto& n : lets) {
        auto c = calls.find(n);
        if (c != calls.end() && !c->second.empty() && *c->second.rbegin() > 0) both.insert(n);
    }
    for (size_t i = 0; i < lines.size(); i++) {
        string ln = lines[i];
        for (auto& n : both) {
            const std::regex r1("\\b(" + alts + ")\\.(" + rx_escape(n) + ")(\\s*=(?!=))", RI);
            ln = std::regex_replace(ln, r1, "$1." + spelling[n] + "_set$3");
            if (in_with[i]) {
                const std::regex r2("(^|\\bThen |\\bElse |:)(\\s*)\\.(" + rx_escape(n) + ")(\\s*=(?!=))", RI);
                ln = std::regex_replace(ln, r2, "$1$2." + spelling[n] + "_set$4");
            }
        }
        lines[i] = ln;
    }
    // the shorter calls padded to the stub's arity, each line's from the right
    std::stable_sort(sites.begin(), sites.end(), [](const Site& x, const Site& y) {
        return x.line != y.line ? x.line < y.line : x.at > y.at;
    });
    static const std::regex then_ws_end(R"(\b(Then|Else)\s*$)", RI), then_call(R"((\b(?:Then|Else)\s*)$)", RI);
    int padded = 0;
    for (auto& s : sites) {
        const int want = *calls[s.name].rbegin();
        if (s.n >= want) continue;
        const string code = code_of(lines[s.line]);
        size_t x = string::npos, y = 0;
        for (auto [p, q] : statements(code))
            if (p == s.at) { x = p; y = q; break; }
        if (x == string::npos) continue;
        string seg = code.substr(x, y - x);
        std::smatch m;
        const std::regex word("\\b" + rx_escape(spelling[s.name]) + "\\s*", RI);
        if (!std::regex_search(seg, m, word)) continue;
        const size_t mstart = size_t(m.position(0)), mend = mstart + size_t(m.length(0));
        string fill;
        if (s.n) {
            for (int k = s.n; k < want; k++) fill += ", 0";
        } else {
            Strs z(size_t(want), "0");
            fill = s.paren ? join(z, ", ") : " " + join(z, ", ");
        }
        if (s.paren) {
            const size_t at = seg.find('(', mend - 1);
            bool ok = false;
            std::pair<size_t, size_t> span;
            if (at != string::npos) span = paren_span(seg, at, ok);
            if (!ok) {
                rep.push_back("WARNING: " + s.name + " call on line " + S((long long)(s.line + 1)) + " spans lines; not padded");
                continue;
            }
            seg = seg.substr(0, span.second) + fill + seg.substr(span.second);
            const string head = seg.substr(0, mstart);
            if (strip(head).empty() || std::regex_search(head, then_ws_end) || strip(head) == ".") {
                if (strip(head).empty()) {
                    const size_t lead_ws = skip_ws(head, 0);
                    seg = head.substr(0, lead_ws) + "Call " + seg.substr(lead_ws);
                } else {
                    seg = std::regex_replace(head, then_call, "$1Call ") + seg.substr(head.size());
                }
            }
        } else {
            seg = rstrip(seg) + fill;
        }
        lines[s.line] = code.substr(0, x) + seg + code.substr(y) + lines[s.line].substr(code.size());
        padded++;
    }
    const std::regex create_re("CreateObject\\(\"" + rx_escape(progid) + "\"\\)", RI);
    for (size_t i : made) {
        std::smatch mo;
        std::regex_search(lines[i], mo, set_re);
        const string var = mo[1].str();
        lines[i] = std::regex_replace(lines[i], create_re, "New " + cls + "   ' UnSpike: " + label + " stands in (vpxshadow.py)");
        rep.push_back(label + " replaced by " + cls + " (" + var + "): the machine's display is the game's");
    }
    Strs out = {"", "'---- UnSpike: " + label + "'s shape, a null object (the machine's own display is the game's)", "Class " + cls};
    std::set<string> names = lets;
    for (auto& [n, c] : calls) names.insert(n);
    for (auto& name : names) {
        const string& sp = spelling[name];
        if (both.count(name)) {
            out.push_back("\tPublic Property Let " + sp + "_set(v) : End Property");
        } else if (lets.count(name)) {
            out.push_back("\tPublic Property Get " + sp + " : " + sp + " = Empty : End Property");
            out.push_back("\tPublic Property Let " + sp + "(v) : End Property");
            continue;
        }
        auto c = calls.find(name);
        const int n = c != calls.end() && !c->second.empty() ? *c->second.rbegin() : 0;
        string args;
        for (int k = 0; k < n; k++) args += (k ? ", a" : "a") + S(k);
        if (const char* v = dmd_value(name))
            out.push_back("\tPublic Function " + sp + "(" + args + ") : " + sp + " = " + v + " : End Function");
        else if (objects.count(name))
            out.push_back("\tPublic Function " + sp + "(" + args + ") : Set " + sp + " = New " + cls + " : End Function");
        else
            out.push_back("\tPublic Function " + sp + "(" + args + ") : " + sp + " = Empty : End Function");
    }
    out.insert(out.end(), {"End Class", ""});
    rep.push_back(fmt("%s: %zu members (%d padded call%s)", cls.c_str(), names.size(), padded, padded == 1 ? "" : "s"));
    return join(out, "\n");
}
// FlexDMD is a separate install too: when its CreateObject fails, the table falls back to its
// desktop DMD (the object Nothing, UseFlexDMD False). The machine's LCD is the display either way.
void flex_optional(Strs& lines, Strs& rep) {
    static const std::regex re(R"x(^(\s*)Set\s+(\w+)\s*=\s*CreateObject\("FlexDMD\.FlexDMD"\))x", RI);
    for (size_t i = 0; i < lines.size(); i++) {
        std::smatch mo;
        if (!std::regex_search(lines[i], mo, re, CONT)) continue;
        const string var = mo[2].str();
        make_optional(lines, i, "Set " + var + " = Nothing : ExecuteGlobal \"UseFlexDMD = False\"", "no FlexDMD here");
        rep.push_back("FlexDMD made optional (" + var + " falls back to the desktop DMD)");
    }
}

// ---- DOF and the playfield sounds the stood-in subs fired ------------------------------
constexpr int NOT_TILTED = -1;
struct Stmt { string sub; std::vector<int> path; string s; };

// every statement inside a Sub or Function, with the If/Case/loop branch it runs in
std::vector<Stmt> walk(const Strs& lines) {
    static const std::regex not_tilted(
        R"(if\s+(?:not\s*\(?\s*\w*tilt\w*\s*\)?|\(?\s*\w*tilt\w*\s*\)?\s*=\s*(?:false|0))\s*then\b)", RI);
    std::vector<Stmt> out;
    string sub;
    bool in = false;
    std::vector<int> path;
    int ids = 0;
    auto fresh = [&](const string& low) {
        if (!low.empty() && std::regex_search(low, not_tilted, CONT)) return NOT_TILTED;
        return ++ids;
    };
    for (auto& line : lines) {
        const string code = code_of(line);
        bool cond_on = false;
        std::vector<int> cond;
        for (auto [a, b] : statements(code)) {
            const string s = strip(code.substr(a, b - a));
            if (s.empty()) continue;
            const string low = lower(s);
            if (cond_on) {
                if (!words_at(low, 0, "end", "if")) out.push_back({sub, cond, s});
                continue;
            }
            string kind, name;
            if (proc_head(s, &kind, &name)) {
                sub = lower(name);
                in = true;
                path.clear();
                continue;
            }
            if (!in) continue;
            if (words_at(low, 0, "end", "sub") || words_at(low, 0, "end", "function")) {
                in = false;
                continue;
            }
            const bool if_ = istarts(low, 0, "if ");
            if (if_ && ends_word(low, "then")) {
                path.push_back(fresh(low));
            } else if (if_ && find_word(low, "then") != string::npos) {
                cond = path;
                cond.push_back(fresh(low));
                cond_on = true;
                out.push_back({sub, cond, strip(s.substr(find_word(low, "then") + 4))});
            } else if (((word_at(low, 0, "elseif") && ends_word(low, "then")) || low == "else" || word_at(low, 0, "case")) &&
                       !path.empty()) {
                path.back() = fresh("");
            } else if ((istarts(low, 0, "select") && low.size() > 6 && is_ws(low[6]) && istarts(low, skip_ws(low, 6), "case")) ||
                       word_at(low, 0, "for") || word_at(low, 0, "do") || word_at(low, 0, "while")) {
                path.push_back(fresh(""));
            } else if ((words_at(low, 0, "end", "if") || words_at(low, 0, "end", "select") || word_at(low, 0, "next") ||
                        word_at(low, 0, "loop") || word_at(low, 0, "wend")) &&
                       !path.empty()) {
                path.pop_back();
            } else {
                out.push_back({sub, path, s});
            }
        }
    }
    return out;
}
// `PadDOF event, state, toy` for each DOF a statement fires
Strs dof_in(const string& stmt) {
    static const std::regex dof_re(R"((?:Call\s+)?DOF\s*\(?\s*([^,()]+?)\s*,\s*([^,()]+?)\s*\)?)", RI);
    static const std::regex fx_re(R"(\bSoundFXDOF\s*\()", RI);
    Strs found;
    if (lower(stmt).find("dof") == string::npos) return found;
    std::smatch mo;
    if (std::regex_match(stmt, mo, dof_re)) found.push_back("PadDOF " + mo[1].str() + ", " + mo[2].str() + ", Empty");
    for (auto it = std::sregex_iterator(stmt.begin(), stmt.end(), fx_re); it != std::sregex_iterator(); ++it) {
        Strs a = call_args(stmt.substr(size_t(it->position(0) + it->length(0))));
        if (a.size() == 4) found.push_back("PadDOF " + a[1] + ", " + a[2] + ", " + a[3]);
    }
    return found;
}
// SOUND_STMT_RE: a PlaySound / RandomSound... call (any case), or a VPW-style Sound<Upper>... sub
bool sound_stmt(const string& s) {
    size_t i = 0;
    if (s.compare(0, 4, "Call") == 0 && s.size() > 4 && is_ws(s[4])) i = skip_ws(s, 4);
    auto after = [&](size_t j) {  // past \w*, then the next non-space
        while (j < s.size() && isword(s[j])) j++;
        j = skip_ws(s, j);
        return j < s.size() ? s[j] : '\0';
    };
    for (const char* w : {"playsound", "randomsound"})
        if (istarts(s, i, w)) {
            const char c = after(i + strlen(w));
            return c != '=' && c != '.';
        }
    if (s.compare(i, 5, "Sound") == 0 && s.compare(i + 5, 2, "FX") != 0 && i + 5 < s.size() && s[i + 5] >= 'A' && s[i + 5] <= 'Z') {
        const char c = after(i + 6);
        return c != '=' && c != '(' && c != '.';
    }
    return false;
}
bool is_sound(const string& stmt, const std::set<string>& shapes) {
    static const std::regex at_re(R"((?:Call\s+)?PlaySoundAt\w*\s*\(?.*,\s*(\w+)\s*\)?)", RI);
    if (!sound_stmt(stmt)) return false;
    std::smatch mo;
    return !(std::regex_match(stmt, mo, at_re) && shapes.count(lower(mo[1].str())));
}
// a sound statement with each SoundFXDOF(snd, event, state, toy) made PadFXSound(snd, toy)
string sound_only(const string& stmt) {
    static const std::regex fx_re(R"(\bSoundFXDOF\s*\()", RI);
    string out;
    size_t i = 0;
    for (auto it = std::sregex_iterator(stmt.begin(), stmt.end(), fx_re); it != std::sregex_iterator(); ++it) {
        const size_t st = size_t(it->position(0)), en = st + size_t(it->length(0));
        if (st < i) continue;
        Strs a = call_args(stmt.substr(en));
        if (a.size() != 4) continue;
        int depth = 0;
        bool q = false;
        size_t j = en;
        for (; j < stmt.size(); j++) {
            const char ch = stmt[j];
            if (ch == '"') q = !q;
            else if (!q && ch == '(') depth++;
            else if (!q && ch == ')') {
                if (depth == 0) break;
                depth--;
            }
        }
        out += stmt.substr(i, st - i) + "PadFXSound(" + a[0] + ", " + a[3] + ")";
        i = j + 1;
    }
    return out + (i < stmt.size() ? stmt.substr(i) : "");
}
bool is_dof(const string& c) { return c.rfind("PadDOF ", 0) == 0; }
Strs feedback(const std::vector<const Stmt*>& stmts, bool sounds, const std::set<string>& shapes) {
    Strs out;
    auto add = [&](const string& c) {
        if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
    };
    for (auto* s : stmts) {
        for (auto& d : dof_in(s->s)) add(d);
        if (sounds && is_sound(s->s, shapes)) add(sound_only(s->s));
    }
    for (size_t i = 0; i < out.size(); i++)
        if (!is_dof(out[i])) {
            out.insert(out.begin() + long(i), "On Error Resume Next");
            break;
        }
    return out;
}
Strs dof_of_sub(const std::vector<Stmt>& stmts, const string& name, bool sounds, const std::set<string>& shapes) {
    const string ln = lower(name);
    std::vector<const Stmt*> pick;
    for (auto& s : stmts)
        if (s.sub == ln && std::all_of(s.path.begin(), s.path.end(), [](int p) { return p == NOT_TILTED; })) pick.push_back(&s);
    return feedback(pick, sounds, shapes);
}
Strs dof_at_fire(const std::vector<Stmt>& stmts, const string& obj, bool sounds, const std::set<string>& shapes) {
    const std::regex fire("\\b" + rx_escape(obj) + "\\.(kick\\w*|autofire|fire)\\b", RI);
    const string lo = lower(obj) + ".";
    std::vector<std::pair<string, std::vector<int>>> where;
    for (auto& s : stmts)
        if (lower(s.s).find(lo) != string::npos && std::regex_search(s.s, fire)) where.push_back({s.sub, s.path});
    std::vector<const Stmt*> pick;
    for (auto& s : stmts)
        for (auto& w : where)
            if (w.first == s.sub && w.second == s.path) { pick.push_back(&s); break; }
    return feedback(pick, sounds, shapes);
}

// handler (`sw001_Hit`, `sol:3`) -> what the bridge's own sub must fire, in the order found
struct Calls {
    std::vector<std::pair<string, Strs>> v;
    const Strs* get(const string& k) const {
        for (auto& [key, c] : v)
            if (key == k) return &c;
        return nullptr;
    }
    void set(const string& k, Strs c) {
        for (auto& [key, old] : v)
            if (key == k) { old = std::move(c); return; }
        v.push_back({k, std::move(c)});
    }
    bool empty() const { return v.empty(); }
};
std::vector<const char*> event_subs(const string& ev) {
    if (ev == "hold") return {"_Hit", "_UnHit"};
    if (ev == "spin" || ev == "pass") return {"_Spin"};
    if (ev == "slingshot") return {"_Slingshot"};
    return {"_Hit"};
}
string event_of(const json::Value& s) { return s.get("event") ? s["event"].str : "hit"; }
Calls dof_calls(const Strs& lines, const json::Value& m, const std::set<string>& shapes) {
    const auto stmts = walk(lines);
    Calls dof;
    for (auto& [name, s] : entries(m["switches"])) {
        const bool snd = truthy(s->get("own_sound"), true);
        for (const char* ev : event_subs(event_of(*s))) dof.set(name + ev, dof_of_sub(stmts, name + ev, snd, shapes));
    }
    const string drain = m["trough"]["drain"].str;
    dof.set(drain + "_Hit", dof_of_sub(stmts, drain + "_Hit", false, shapes));
    for (auto& [k, s] : entries(m["saucers"])) dof.set(k + "_Hit", dof_of_sub(stmts, k + "_Hit", k != drain, shapes));
    const json::Value& p = m["plunger"];
    if (truthy(m.get("plunger"), false))  // the lane's own subs no longer run (PAD-1099)
        for (const char* ev : {"_Hit", "_UnHit"}) dof.set(p["lane_trigger"].str + ev, dof_of_sub(stmts, p["lane_trigger"].str + ev, true, shapes));
    std::map<string, string> fires = {{"bsTrough.SolOut", m["trough"]["release"].str}};
    for (auto& [k, s] : entries(m["saucers"])) fires["bs" + k + ".SolOut"] = k;
    if (truthy(m.get("plunger"), false)) fires["PadAutoPlunge"] = p["autoplunge"].str;
    for (auto& [num, s] : entries(m["solenoids"])) {
        const string cb = (*s)["callback"].str;
        auto f = fires.find(cb);
        if (f != fires.end()) dof.set("sol:" + num, dof_at_fire(stmts, f->second, cb != "PadAutoPlunge", shapes));
    }
    Calls out;
    for (auto& [k, c] : dof.v)
        if (!c.empty()) out.v.push_back({k, c});
    return out;
}
string sound_name(const string& stmt) {
    const size_t a = stmt.find('"');
    if (a != string::npos) {
        const size_t b = stmt.find('"', a + 1);
        if (b != string::npos) return stmt.substr(a + 1, b - a - 1);
    }
    return stmt.substr(0, stmt.find_first_of(" \t"));
}

// ---- the bridge ------------------------------------------------------------------------
bool calls_orig(const json::Value& m, const string& name) {
    if (truthy(m.get("orig_hits"), true)) return true;
    for (auto& n : m["orig_keep"].arr)
        if (lower(n.str) == lower(name)) return true;
    return false;
}
// name -> lamp entry: the table's own lights, then the retrofit ones
std::vector<std::pair<string, const json::Value*>> mapped_lights(const json::Value& m) {
    std::vector<std::pair<string, const json::Value*>> out;
    for (const json::Value* t : {&m["lamps"], &m["retrofit_lights"]["lights"]})
        for (auto& [k, v] : entries(*t)) {
            if (v->type != json::Value::Object) continue;
            auto it = std::find_if(out.begin(), out.end(), [&](auto& e) { return e.first == k; });
            if (it == out.end()) out.push_back({k, v});
            else it->second = v;
        }
    return out;
}
int lamp_number(const json::Value& leds) { return 1000 + leds[0][0].i() * 100 + leds[0][1].i(); }
std::map<int, Strs> lamp_groups(const json::Value& m) {
    std::map<int, Strs> g;
    for (auto& [name, v] : mapped_lights(m)) g[lamp_number((*v)["leds"])].push_back(name);
    return g;
}
std::map<int, std::vector<const json::Value*>> lamp_calls(const json::Value& m) {
    std::map<int, std::vector<const json::Value*>> out;
    for (auto& [name, v] : entries(m["lamp_calls"]))
        // PAD-2023: `raw` is a raw_lamp_rewrite or raw_coil_rewrite number: the sub gets that
        // level, 0..255 (TMNT LE's glider servo, a position)
        if (v->type == json::Value::Object) out[v->get("raw") ? (*v)["raw"].i() : lamp_number((*v)["leds"])].push_back(v);
    return out;
}
std::vector<std::pair<string, string>> flipper_subs(const json::Value& m, const std::map<string, bool>& had) {
    std::vector<std::pair<string, string>> flips;
    for (auto& [k, v] : entries(m["flippers"])) flips.push_back({k, v->str});
    if (flips.empty())
    {
        static const char* const defaults[][2] = {{"sLLFlipper", "SolLFlipper"}, {"sLRFlipper", "SolRFlipper"},
                                                  {"sULFlipper", "SolULFlipper"}, {"sURFlipper", "SolURFlipper"}};
        for (auto& d : defaults) {
            auto it = had.find(d[1]);
            if (it != had.end() && it->second) flips.push_back({d[0], d[1]});
        }
    }
    return flips;
}
bool had_(const std::map<string, bool>& had, const string& k) {
    auto it = had.find(k);
    return it != had.end() && it->second;
}

// the coin door's service buttons on 7 8 9 0 and the arrow keys (VPM's coin door keys)
struct Key { int code, sw; const char* what; };
const Key SERVICE_KEYS[] = {{8, 9011, "7: Service Back"}, {9, 9010, "8: Service Minus"},
                            {10, 9009, "9: Service Plus"}, {11, 9008, "0: Service Select"}};
const Key ARROW_KEYS[] = {{200, 9010, "Up: Service Minus"}, {208, 9009, "Down: Service Plus"},
                          {203, 9011, "Left: Service Back"}, {205, 9008, "Right: Service Select"}};
Strs arrow_function_vbs() {
    Strs out = {"' UnSpike: the arrow keys on the coin door's buttons (vpxshadow.py, PAD-1482):",
                "' Up Minus, Down Plus, Left Back, Right Select. An arrow Visual Pinball",
                "' has for one of its own keys stays its own.",
                "Function PadArrow(ByVal k)",
                "\tPadArrow = 0",
                "\tSelect Case k"};
    for (auto& k : ARROW_KEYS) out.push_back(fmt("\t\tCase %d PadArrow = %d   ' %s", k.code, k.sw, k.what));
    out.insert(out.end(), {"\t\tCase Else Exit Function",
                           "\tEnd Select",
                           "\tDim n, v",
                           "\tOn Error Resume Next",
                           "\tFor Each n In Array(\"LeftFlipperKey\", \"RightFlipperKey\", \"StagedLeftFlipperKey\", "
                           "\"StagedRightFlipperKey\", \"LeftMagnaSave\", \"RightMagnaSave\", \"PlungerKey\", \"StartGameKey\", "
                           "\"AddCreditKey\", \"AddCreditKey2\", \"LockbarKey\", \"LeftTiltKey\", \"RightTiltKey\", "
                           "\"CenterTiltKey\", \"MechanicalTilt\")",
                           "\t\tv = Empty : v = Eval(n)",
                           "\t\tIf v = k Then PadArrow = 0",
                           "\tNext",
                           "\tOn Error Goto 0",
                           "End Function"});
    return out;
}
Strs with_service_keys(const Strs& lines) {
    Strs out;
    string sub;
    for (auto& ln : lines) {
        const string s = strip(ln);
        if (s == "Sub Table1_KeyDown(ByVal KeyCode)" || s == "Sub Table1_KeyUp(ByVal KeyCode)") {
            sub = s.find("KeyDown") != string::npos ? "True" : "False";
            if (sub == "True")
                for (auto& a : arrow_function_vbs()) out.push_back(a);
            out.push_back(ln);
            for (auto& k : SERVICE_KEYS)
                out.push_back(fmt("\tIf KeyCode = %d Then Controller.Switch(%d) = %s   ' %s", k.code, k.sw, sub.c_str(), k.what));
            out.push_back("\tIf PadArrow(KeyCode) Then Controller.Switch(PadArrow(KeyCode)) = " + sub +
                          "   ' arrows: Up Minus, Down Plus, Left Back, Right Select");
            continue;
        }
        string l = ln;
        if (!sub.empty() && s == "End Sub") {
            sub.clear();
        } else if (!sub.empty() && (s == "Table1_KeyDown_orig KeyCode" || s == "Table1_KeyUp_orig KeyCode")) {
            l = ln.substr(0, skip_ws(ln, 0)) + "If (KeyCode < 8 Or KeyCode > 11) And PadArrow(KeyCode) = 0 Then " + s;
        }
        out.push_back(l);
    }
    return out;
}

// nFozzy's arming (nfozzy_arming): flipper coil const -> [(bat, press flag)]; an empty bat is a
// table that sets the press flag itself
using NfzArm = std::map<string, std::vector<std::pair<string, string>>>;

// PAD-1994: `PadHasItems("A B")` in a map's extra_vbs becomes True when the table has every object
// named, else False, answered here from the table's objects. Windows VPX stops a table with
// "Variable is undefined" on a run-time Eval of a name it lacks, On Error Resume Next or not (the
// Rush tribute with Mike St P's bulb names), so the script never probes (vpxshadow.py's has_items).
string has_items(const string& text, const std::set<string>* names) {
    static const std::regex re(R"x(PadHasItems\("([\w ]+)"\))x");
    string out;
    size_t last = 0;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), re); it != std::sregex_iterator(); ++it) {
        const auto& mo = *it;
        bool all = names != nullptr;
        std::istringstream ws(mo[1].str());
        for (string w; all && ws >> w;) all = names->count(lower(w)) > 0;
        out += text.substr(last, size_t(mo.position(0)) - last) + (all ? "True" : "False");
        last = size_t(mo.position(0) + mo.length(0));
    }
    return out + text.substr(last);
}

// ---- the nudge keys (issue #10). A scripted tribute nudges from its own Table1_KeyDown, most
// of them only while their own game is running (JPSalas's `If bGameInPlay AND NOT Tilted Then`,
// Munsters' `ElseIf bGameInPlay`): in a shadow game that game never starts, so the keys did
// nothing. The machine takes each tilt key whose nudge the table writes on one line (`If keycode =
// LeftTiltKey Then Nudge 90, 8:PlaySound ...:CheckTilt`), keeping the nudge and its sound but not
// the shadow game's CheckTilt; a key the table never handles nudges the table's own way, at the
// force of its other nudges. A key the table handles over several lines stays the table's
// (Black Knight's, which are not guarded).
struct NudgeKey { string key, stmt; };
std::vector<NudgeKey> nudge_keys(const Strs& lines, Strs& rep) {
    std::vector<NudgeKey> out;
    SubHead h;
    size_t a = lines.size();
    for (size_t i = 0; i < lines.size() && a == lines.size(); i++)
        if (sub_header(rstrip(lines[i]), "Table1_KeyDown_orig", h)) a = i;
    if (a == lines.size()) return out;
    const size_t b = sub_end(lines, a);
    static const std::regex one(R"(^\s*if\s+keycode\s*=\s*(left|right|center)tiltkey\s+then\s+(\S.*)$)", RI);
    static const std::regex force(R"(\bnudge\s+-?\d+(?:\.\d+)?\s*,\s*(\d+(?:\.\d+)?))", RI);
    struct Dir { const char* key; const char* low; const char* angle; };
    const Dir dirs[] = {{"LeftTiltKey", "left", "90"}, {"RightTiltKey", "right", "270"}, {"CenterTiltKey", "center", "0"}};
    std::map<string, string> found;
    std::set<string> used;
    string f;
    for (size_t i = a + 1; i < b; i++) {
        const string code = rstrip(code_of(lines[i]));
        std::smatch mo;
        if (f.empty() && std::regex_search(code, mo, force)) f = mo[1].str();
        for (auto& d : dirs)
            if (has_ci(code, string(d.low) + "tiltkey")) used.insert(d.low);
        if (!std::regex_match(code, mo, one)) continue;
        Strs keep;
        bool nudges = false;
        for (auto& s : statement_texts(mo[2].str())) {
            const string t = strip(s);
            if (t.empty() || istarts(t, 0, "checktilt")) continue;
            if (istarts(t, 0, "nudge")) nudges = true;
            keep.push_back(t);
        }
        const string low = lower(mo[1].str());
        if (nudges && !found.count(low)) found[low] = join(keep, " : ");
    }
    if (f.empty()) f = "2";
    Strs said;
    for (auto& d : dirs) {
        if (found.count(d.low)) {
            out.push_back({d.key, found[d.low]});
            said.push_back(string(d.key) + " (the table's)");
        } else if (!used.count(d.low)) {
            out.push_back({d.key, string("Nudge ") + d.angle + ", " + f});
            said.push_back(string(d.key) + " (Nudge " + d.angle + ", " + f + ")");
        }
    }
    if (!said.empty()) rep.push_back("nudge keys the machine's, never the shadow game's: " + join(said, ", "));
    return out;
}

struct Gen {
    const json::Value& m;
    const std::map<string, bool>& had;
    const std::vector<NudgeKey>& nudges;
    const std::vector<std::pair<string, string>>& quiet;
    const Calls& dof;
    const Strs& lightseqs;
    const NfzArm& nfz;
    const std::set<string>* names;
};

string gen(const Gen& g) {
    const json::Value& m = g.m;
    const json::Value& cab = m["cabinet"];
    auto fx = [&](const string& h) {
        string o;
        if (auto* c = g.dof.get(h))
            for (auto& x : *c) o += " : " + x;
        return o;
    };
    auto also = [](const json::Value& s) { return s.get("also") && !s["also"].str.empty() ? " : " + s["also"].str : string(); };
    const auto groups = lamp_groups(m);
    const auto lcalls = lamp_calls(m);
    const bool lamps = !groups.empty() || !lcalls.empty();
    const auto saucers = entries(m["saucers"]);
    Strs out = {"", "", "'" + string(70, '='), "'==== UnSpike: the SPIKE 2 game drives this table (spike2-vpx's vpxshadow.py) ====",
                "'" + string(70, '='),
                "' UnSpike: the table's own playfield sounds play beside the machine's switches and coils",
                "Dim bsTrough"};
    for (auto& [k, s] : saucers) out.push_back("Dim bs" + k);
    out.insert(out.end(), {"", "' the B2S.Server LoadEM made (DOF, the backglass): `Controller` is",
                           "' UnSpike.Controller once Table1_Init has run, so B2S calls go here",
                           "Dim PadB2S, PadShadowDOFOn",
                           "Function PadB2SCtl",
                           "\tIf IsObject(PadB2S) Then Set PadB2SCtl = PadB2S Else Set PadB2SCtl = Controller",
                           "End Function",
                           "Function PadB2SText(t)   ' controller.vbs as it loads: its B2S calls to PadB2SCtl",
                           "\tDim re : Set re = New RegExp",
                           "\tre.Pattern = \"\\bController\\.B2S\" : re.IgnoreCase = True : re.Global = True",
                           "\tt = re.Replace(t, \"PadB2SCtl.B2S\")",
                           // controller.vbs's DOF sub: its events to UnSpike's DOF when that is up
                           // (spike2-vpx's padmigrate.shadow_dof_script); scores stay on B2S
                           "\tre.Pattern = \"\\bPadB2SCtl\\.B2SSetData[ \\t]+(?=DOFevent\\b)\"",
                           "\tt = re.Replace(t, \"PadSendShadowDOF \")",
                           "\tre.Pattern = \"(\\bSub[ \\t]+DOF[ \\t]*\\([ \\t]*DOFevent[ \\t]*,[ \\t]*State[ \\t]*\\)[ \\t]*\\r?\\n[ \\t]*If[ \\t]+)B2SOn([ \\t]+Then\\b)\"",
                           "\tPadB2SText = re.Replace(t, \"$1(B2SOn Or PadShadowDOFOn)$2\")",
                           "End Function",
                           "Sub PadSendShadowDOF(eventNumber, level)   ' a DOF event of controller.vbs's",
                           "\tIf PadShadowDOFOn Then",
                           "\t\tController.PadDOF \"E\", eventNumber, level",
                           "\tElse",
                           "\t\tPadB2SCtl.B2SSetData eventNumber, level",
                           "\tEnd If",
                           "End Sub"});
    if (!g.dof.empty() || truthy(m.get("flipper_dof"), false))
        out.insert(out.end(), {"Sub PadDOF(e, s, toy)   ' a DOF call of the table's, from a sub the bridge stands in for",
                               "\tOn Error Resume Next   ' a table without controller.vbs has no DOF",
                               "\tIf Not IsEmpty(toy) Then",
                               "\t\tIf DOFeffects(toy) <> 1 And DOFeffects(toy) <> 2 Then Exit Sub   ' as SoundFXDOF",
                               "\tEnd If",
                               "\tDOF e, s",
                               "End Sub"});
    bool fxsound = false;
    for (auto& [k, c] : g.dof.v)
        for (auto& x : c) fxsound |= x.find("PadFXSound(") != string::npos;
    if (fxsound)
        out.insert(out.end(), {"Function PadFXSound(snd, toy)   ' SoundFXDOF's sound: none where the cabinet's toy stands in",
                               "\tDim v : v = 0",
                               "\tOn Error Resume Next   ' a table without controller.vbs has no DOFeffects",
                               "\tv = DOFeffects(toy)",
                               "\tOn Error Goto 0",
                               "\tIf v = 1 Then PadFXSound = \"\" Else PadFXSound = snd",
                               "End Function"});
    // ---- Init
    if (had_(g.had, "PadLoadEM"))
        out.insert(out.end(), {"", "' B2S.Server (DOF, the backglass) whatever DMD the table is set to;",
                               "' the table's own LoadEM calls come here and do nothing once it ran",
                               "Sub PadLoadEM",
                               "\tOn Error Resume Next   ' a table without controller.vbs has no B2S",
                               "\tIf IsEmpty(B2SOn) Then LoadEM",
                               "End Sub"});
    out.insert(out.end(), {"", "Sub Table1_Init"});
    if (had_(g.had, "PadLoadEM")) out.push_back("\tPadLoadEM                   ' before the table's init: its If B2SOn set-up runs");
    if (had_(g.had, "Table1_Init")) out.push_back("\tTable1_Init_orig            ' the table's own physics, sounds, attract");
    const auto& tr = m["trough"];
    string sw;
    for (auto& n : tr["switches"].arr) sw += "," + S(1000 + n.i());
    for (size_t k = tr["switches"].size(); k < 7; k++) sw += ",0";
    out.insert(out.end(), {"\tOn Error Resume Next",
                           "\tIf IsObject(Controller) Then",
                           "\t\tIf Not Controller Is Nothing Then Set PadB2S = Controller",
                           "\tEnd If",
                           "\tSet Controller = CreateObject(" + vb(PROGID) + ")",
                           "\tIf Err Then MsgBox " + vb(string("Can't load ") + PROGID + ": ") + " & Err.Description",
                           "\tController.GameName = " + vb(m["title"].str),
                           "\tIf IsObject(PadB2S) Then Controller.PadB2S PadB2S",
                           "\tErr.Clear",
                           // UnSpike's own DOF (Config > DOF), unless B2S.Server's DirectOutput has the cabinet
                           "\tPadShadowDOFOn = CBool(Controller.PadShadowDOFInit(Eval(\"cGameName\")))",
                           "\tErr.Clear",
                           "\tController.Run GetPlayerHWnd",
                           "\tIf Err Then MsgBox \"Can't start the game: \" & Err.Description",
                           "\tOn Error Goto 0",
                           "\tPinMAMETimer.Interval = PinMAMEInterval",
                           "\tPinMAMETimer.Enabled = True",
                           "\tSet bsTrough = New cvpmBallStack",
                           string("\t\tbsTrough.") + (tr["switches"].size() == 8 ? "InitSw8 0" : "InitSw 0") + sw,
                           "\t\tbsTrough.Balls = " + S(tr.get("balls") ? tr["balls"].i() : 6),
                           "\t\tbsTrough.InitKick " + tr["release"].str + ", " + S(tr["kick"][0].i()) + ", " + S(tr["kick"][1].i())});
    for (auto& [name, s] : entries(m["switches"]))
        if (event_of(*s) == "drop" && truthy(s->get("up_closed"), false))
            out.push_back("\tController.Switch(" + S(1000 + (*s)["id"].i()) + ") = True   ' " + name + " stands");
    for (auto& [k, s] : saucers) {
        out.push_back("\tSet bs" + k + " = New cvpmBallStack");
        if (truthy(s->get("stack"), false) || truthy(s->get("kick_from"), false)) {
            // a lock lane (PAD-901): the kicker takes each ball in and the stack rolls it down to
            // the lowest free switch; kick_from (PAD-905): the ball leaves by another kicker
            Strs sw = {S(1000 + (*s)["switch"].i())};
            for (auto& n : (*s)["stack"].arr) sw.push_back(S(1000 + n.i()));
            while (sw.size() < 7) sw.push_back("0");
            sw.resize(7);
            out.push_back("\t\tbs" + k + ".InitSw 0," + join(sw, ","));
            out.push_back(fmt("\t\tbs%s.InitKick %s, %d, %d", k.c_str(),
                              (truthy(s->get("kick_from"), false) ? (*s)["kick_from"].str : k).c_str(), (*s)["dir"].i(), (*s)["power"].i()));
        } else {
            out.push_back(fmt("\t\tbs%s.InitSaucer %s, %d, %d, %d", k.c_str(), k.c_str(), 1000 + (*s)["switch"].i(), (*s)["dir"].i(),
                              (*s)["power"].i()));
        }
        out.push_back("\t\tbs" + k + ".KickZ = " + (s->get("kickz") ? py_num((*s)["kickz"].d()) : string("0")));
    }
    if (lamps) {
        out.push_back("\t' the machine's lamps: the shadow game's light shows stop, ours start");
        for (auto& seq : g.lightseqs) out.push_back("\t" + seq + ".StopPlay");
        out.insert(out.end(), {"\tPadLampsInit", "\tSet LampCallback = GetRef(\"PadUpdateLamps\")"});
    }
    if (const json::Value* after = m.get("after_init")) {
        if (after->type == json::Value::String) out.push_back("\t" + after->str);
        for (auto& l : after->arr) out.push_back("\t" + l.str);
    }
    out.insert(out.end(), {"End Sub", "", "Sub Table1_Exit", "\tOn Error Resume Next", "\tController.Stop"});
    if (had_(g.had, "Table1_Exit")) out.push_back("\tTable1_Exit_orig");
    out.insert(out.end(), {"\tController.PadDOFFinish",
                           "\tController.PadB2SFinish",
                           "\tIf IsObject(PadB2S) Then PadB2S.Stop  ' its backglass closes with the table",
                           "End Sub",
                           "Sub Table1_Paused : Controller.Pause = 1 : End Sub",
                           "Sub Table1_UnPaused : Controller.Pause = 0 : End Sub", ""});
    // ---- keys
    Strs skip;
    for (auto& k : m["keys_skip_orig"].arr) skip.push_back(k.str);
    const auto flips = flipper_subs(m, g.had);
    if (!flips.empty())
        for (const char* k : {"LeftFlipperKey", "RightFlipperKey"})
            if (std::find(skip.begin(), skip.end(), k) == skip.end()) skip.push_back(k);
    std::vector<std::pair<string, int>> keymap = {
        {"StartGameKey", cab["start"].i()}, {"LeftFlipperKey", cab["left_flipper"].i()}, {"RightFlipperKey", cab["right_flipper"].i()}};
    if (cab["up_right_flipper"].i()) keymap.push_back({"RightFlipperKey", cab["up_right_flipper"].i()});
    if (cab["up_left_flipper"].i()) keymap.push_back({"LeftFlipperKey", cab["up_left_flipper"].i()});
    // one key, or several: a tribute that reads its Action button from more than one key (the TMNT
    // Glider: the lockbar key, Enter, = and C) has cabinets wired to any of them (PAD-2023)
    if (cab["launch"].i()) {
        if (!cab["launch_key"].str.empty()) keymap.push_back({cab["launch_key"].str, cab["launch"].i()});
        for (auto& k : cab["launch_key"].arr) keymap.push_back({k.str, cab["launch"].i()});
    }
    // the nudge keys (nudge_keys) and the tilt bob: Visual Pinball's plumb, or a cabinet's, presses
    // MechanicalTilt, which is the machine's TILT PENDULUM and never the shadow game's CheckTilt
    const int tilt = cab["tilt"].i();
    for (auto& n : g.nudges) skip.push_back(n.key);
    if (tilt) skip.push_back("MechanicalTilt");
    Strs keys;
    if (!g.nudges.empty()) {
        keys = {"Sub PadNudge(ByVal KeyCode)", "\tOn Error Resume Next   ' UnSpike: the table's nudge, whatever its sound needs"};
        for (auto& n : g.nudges) keys.push_back("\tIf KeyCode = " + n.key + " Then " + n.stmt);
        keys.insert(keys.end(), {"End Sub", ""});
    }
    keys.push_back("Sub Table1_KeyDown(ByVal KeyCode)");
    for (auto& [k, n] : keymap) keys.push_back("\tIf KeyCode = " + k + " Then Controller.Switch(" + S(n) + ") = True");
    if (cab["coin"].i()) keys.push_back("\tIf KeyCode = AddCreditKey Then vpmTimer.PulseSw " + S(cab["coin"].i()));
    // a pulse, as core.vbs's cvpmNudge.DoMechTilt: a plumb may never send the key back up
    if (tilt) keys.push_back("\tIf KeyCode = MechanicalTilt Then vpmTimer.PulseSw " + S(tilt));
    if (!g.nudges.empty()) keys.push_back("\tPadNudge KeyCode");
    for (int down = 1; down >= 0; down--) {
        const string orig = down ? "Table1_KeyDown_orig KeyCode" : "Table1_KeyUp_orig KeyCode";
        const bool had_orig = had_(g.had, down ? "Table1_KeyDown" : "Table1_KeyUp");
        if (!down) {
            keys.insert(keys.end(), {"End Sub", "Sub Table1_KeyUp(ByVal KeyCode)"});
            for (auto& [k, n] : keymap) keys.push_back("\tIf KeyCode = " + k + " Then Controller.Switch(" + S(n) + ") = False");
        }
        if (!skip.empty()) {
            keys.push_back("\tSelect Case KeyCode");
            keys.push_back("\t\tCase " + join(skip, ", "));
            if (down) keys.push_back("\t\t\t' the machine's keys: never the shadow game's");
            keys.push_back("\t\tCase Else");
            if (had_orig) keys.push_back("\t\t\t" + orig);
            keys.push_back("\tEnd Select");
        } else if (had_orig) {
            keys.push_back("\t" + orig);
        }
    }
    keys.insert(keys.end(), {"End Sub", ""});
    for (auto& l : with_service_keys(keys)) out.push_back(l);
    // ---- the trough
    const string drain = tr["drain"].str;
    out.insert(out.end(), {"Sub " + drain + "_Hit", "\tbsTrough.AddBall Me", "\tPlaySoundAt \"fx_drain\", " + drain});
    if (auto* c = g.dof.get(drain + "_Hit"))
        for (auto& x : *c) out.push_back("\t" + x);
    out.push_back("End Sub");
    if (truthy(m.get("plunger"), false)) {
        // the plunger lane's switch and PadAutoPlunge, the machine's launch coil. The lane's own
        // subs obey orig_hits like every other switch's (PAD-1099)
        const json::Value& p = m["plunger"];
        const string lane = p["lane_trigger"].str;
        const bool orig = calls_orig(m, lane);
        const int lsw = 1000 + p["lane_switch"].i();
        out.push_back("Sub " + lane + "_Hit : Controller.Switch(" + S(lsw) + ") = True" +
                      (orig && had_(g.had, lane + "_Hit") ? " : " + lane + "_Hit_orig" : fx(lane + "_Hit")) + " : End Sub");
        out.push_back("Sub " + lane + "_UnHit : Controller.Switch(" + S(lsw) + ") = False" +
                      (orig && had_(g.had, lane + "_UnHit") ? " : " + lane + "_UnHit_orig" : fx(lane + "_UnHit")) + " : End Sub");
        // PAD-960: a Plunger the patched file makes a solenoid launcher fires at full strength
        // on Fire; an impulse plunger (cvpmImpulseP) has AutoFire
        out.push_back("Sub PadAutoPlunge(e) : If e Then " + p["autoplunge"].str + "." +
                      (truthy(p.get("auto_plunger"), false) ? "Fire" : "AutoFire") + " : End If : End Sub");
    }
    // ---- switches
    out.push_back("");
    bool pass = false;
    for (auto& [name, s] : entries(m["switches"])) pass |= event_of(*s) == "pass";
    if (pass)
        out.insert(out.end(), {"Dim PadPassAt",
                               "Sub PadPassSw(sw)",
                               "\tIf IsEmpty(PadPassAt) Then Set PadPassAt = CreateObject(\"Scripting.Dictionary\")",
                               "\tIf PadPassAt.Exists(sw) Then",
                               "\t\tIf GameTime - PadPassAt(sw) < 600 Then PadPassAt(sw) = GameTime : Exit Sub",
                               "\tEnd If",
                               "\tPadPassAt(sw) = GameTime",
                               "\tvpmTimer.PulseSw sw",
                               "End Sub"});
    const auto& helpers = m["helper_balls"].arr;
    if (!helpers.empty()) {
        out.insert(out.end(), {"Function PadHelperBall()   ' ActiveBall is one of the tribute's unseen helper balls",
                               "\tDim b, y",
                               "\tPadHelperBall = False",
                               "\tOn Error Resume Next",
                               "\tSet b = ActiveBall",
                               "\tIf Not IsObject(b) Then Exit Function",
                               "\tOn Error GoTo 0",
                               "\ty = False"});
        for (auto& h : helpers) out.push_back("\tIf IsObject(" + h.str + ") Then y = y Or (b Is " + h.str + ")");
        out.insert(out.end(), {"\tPadHelperBall = y", "End Function"});
    }
    const string guard = "\tIf PadHelperBall() Then Exit Sub";
    const bool hb = !helpers.empty();
    for (auto& [name, sp] : entries(m["switches"])) {
        const json::Value& s = *sp;
        const string ev = event_of(s);
        const int sid = 1000 + s["id"].i();
        auto orig = [&](const char* e) { return had_(g.had, name + e) && calls_orig(m, name); };
        if (ev == "hit") {
            string pulse = "vpmTimer.PulseSw " + S(sid);
            const string rest = orig("_Hit") ? " : " + name + "_Hit_orig" : fx(name + "_Hit") + also(s);
            const bool up = truthy(s.get("up"), false), unless = !s["unless"].str.empty();
            if (unless) pulse = "If Not (" + s["unless"].str + ") Then " + pulse;
            if (up || unless) {
                out.push_back("Sub " + name + "_Hit");
                if (hb) out.push_back(guard);
                if (up && unless) out.insert(out.end(), {"\tIf ActiveBall.VelY < 0 Then", "\t\t" + pulse, "\tEnd If"});
                else out.push_back(up ? "\tIf ActiveBall.VelY < 0 Then " + pulse : "\t" + pulse);
                if (!rest.empty()) out.push_back("\t" + rest.substr(3));
                out.push_back("End Sub");
            } else if (hb) {
                out.insert(out.end(), {"Sub " + name + "_Hit", guard, "\t" + pulse + rest, "End Sub"});
            } else {
                out.push_back("Sub " + name + "_Hit : " + pulse + rest + " : End Sub");
            }
        } else if (ev == "hold") {
            string b1 = "Controller.Switch(" + S(sid) + ") = True", b0 = "Controller.Switch(" + S(sid) + ") = False";
            // `sync`: a sub of the map's extra_vbs that sets this switch (and its neighbours) from
            // the balls it counts, called on Hit and UnHit instead (Sword of Rage's lock triggers)
            if (!s["sync"].str.empty()) b1 = b0 = s["sync"].str;
            b1 += orig("_Hit") ? " : " + name + "_Hit_orig" : fx(name + "_Hit") + also(s);
            b0 += orig("_UnHit") ? " : " + name + "_UnHit_orig" : fx(name + "_UnHit");
            auto tail = [](const string& b) {  // what follows the switch statement (Python's split(" : ", 1)[1:])
                Strs o;
                const size_t at = b.find(" : ");
                if (at != string::npos) o.push_back("\t" + b.substr(at + 3));
                return o;
            };
            if (!s["knock"].str.empty()) {
                // PAD-1121: a ball held in the trigger (Munsters' Herman magnet) is knocked off the
                // opto by the next ball on the real machine; here a ball arriving while another sits
                // in the trigger and `knock` holds opens the switch until the trigger is empty
                const string n = "PadIn_" + name, k = "PadKnocked_" + name;
                out.push_back("Dim " + n + ", " + k);
                out.push_back("Sub " + name + "_Hit");
                if (hb) out.push_back(guard);
                out.insert(out.end(), {"\t" + n + " = " + n + " + 1", "\tIf " + n + " > 1 Then",
                                       "\t\tIf " + s["knock"].str + " Then " + k + " = True", "\tEnd If",
                                       "\tController.Switch(" + S(sid) + ") = Not CBool(" + k + ")"});
                for (auto& x : tail(b1)) out.push_back(x);
                out.push_back("End Sub");
                out.push_back("Sub " + name + "_UnHit");
                if (hb) out.push_back(guard);
                out.insert(out.end(), {"\t" + n + " = " + n + " - 1", "\tIf " + n + " <= 0 Then " + n + " = 0 : " + k + " = False",
                                       "\tController.Switch(" + S(sid) + ") = (" + n + " > 0) And Not CBool(" + k + ")"});
                for (auto& x : tail(b0)) out.push_back(x);
                out.push_back("End Sub");
            } else if (hb) {
                out.insert(out.end(), {"Sub " + name + "_Hit", guard, "\t" + b1, "End Sub", "Sub " + name + "_UnHit", guard, "\t" + b0, "End Sub"});
            } else {
                out.push_back("Sub " + name + "_Hit : " + b1 + " : End Sub");
                out.push_back("Sub " + name + "_UnHit : " + b0 + " : End Sub");
            }
        } else if (ev == "spin" || ev == "pass") {
            const string body = (ev == "spin" ? "vpmTimer.PulseSw " : "PadPassSw ") + S(sid) +
                                (orig("_Spin") ? " : " + name + "_Spin_orig" : fx(name + "_Spin") + also(s));
            out.push_back("Sub " + name + "_Spin : " + body + " : End Sub");
        } else if (ev == "slingshot") {
            const string body = "vpmTimer.PulseSw " + S(sid) +
                                (orig("_Slingshot") ? " : " + name + "_Slingshot_orig" : fx(name + "_Slingshot") + also(s));
            out.push_back("Sub " + name + "_Slingshot : " + body + " : End Sub");
        } else {  // latch, drop: the switch stays as the hit left it
            string body = "Controller.Switch(" + S(sid) + ") = " + (ev == "drop" && truthy(s.get("up_closed"), false) ? "False" : "True");
            if (!s["call"].str.empty()) body += " : " + s["call"].str;
            body += orig("_Hit") ? " : " + name + "_Hit_orig" : fx(name + "_Hit") + also(s);
            if (hb) out.insert(out.end(), {"Sub " + name + "_Hit", guard, "\t" + body, "End Sub"});
            else out.push_back("Sub " + name + "_Hit : " + body + " : End Sub");
        }
    }
    for (auto& [sub, names] : entries(m["drop_resets"])) {
        Strs sets;
        for (auto& n : names->arr) {
            const auto& s = m["switches"][n.str.c_str()];
            sets.push_back("Controller.Switch(" + S(1000 + s["id"].i()) + ") = " + (truthy(s.get("up_closed"), false) ? "True" : "False"));
        }
        out.push_back("Sub " + sub + "(e) : If e Then " + join(sets, " : ") + " : End If : End Sub");
    }
    // ---- lamps
    if (lamps) {
        out.insert(out.end(), {"", "'---- the machine's lamps: number 1000 + node * 100 + LED index, one",
                               "'     table light (or several) per insert; core.vbs calls LampCallback",
                               "'     every tick with UseLamps = 0, and this reads ChangedLamps itself",
                               "'     The dictionaries are made in PadLampsInit, not by top-level",
                               "'     code here: Iron Maiden's script stops running its top level",
                               "'     before this tail, and a Set up here never happened",
                               "Dim PadLamps, PadLampState, PadTick, PadDark, PadCalls, PadLampHome",
                               "Sub PadLampsInit",
                               "\tSet PadLamps = CreateObject(\"Scripting.Dictionary\")",
                               "\tSet PadLampState = CreateObject(\"Scripting.Dictionary\")",
                               "\tSet PadLampHome = CreateObject(\"Scripting.Dictionary\")",
                               "\tPadTick = 0"});
        for (auto& [num, names] : groups) out.push_back("\tPadLamps.Add \"" + S(num) + "\", Array(" + join(names, ", ") + ")");
        out.push_back("\tSet PadCalls = CreateObject(\"Scripting.Dictionary\")");
        for (auto& [num, calls] : lcalls) {
            Strs a;
            for (auto* c : calls)
                a.push_back("Array(GetRef(" + vb((*c)["call"].str) + "), " + (c->get("arg") ? vb_value((*c)["arg"]) : string("0")) + ")");
            out.push_back("\tPadCalls.Add \"" + S(num) + "\", Array(" + join(a, ", ") + ")");
        }
        Strs dark;
        for (auto& d : m["dark"].arr) dark.push_back(d.str);
        out.insert(out.end(), {"\tPadDark = Array(" + join(dark, ", ") + ")",
                               "\tPadReassertLamps",
                               "End Sub",
                               "Sub PadUpdateLamps",
                               "\tDim chg, ii, o, k, c, f",
                               "\tchg = Controller.ChangedLamps",
                               "\tIf IsEmpty(chg) Then Exit Sub",
                               "\tFor ii = 0 To UBound(chg)",
                               "\t\tk = CStr(chg(ii, 0))",
                               "\t\tIf PadLamps.Exists(k) Then",
                               "\t\t\tPadLampState(k) = chg(ii, 1)",
                               "\t\t\tFor Each o In PadLamps(k) : PadLampSet o, chg(ii, 1) : Next",
                               "\t\tEnd If",
                               "\t\tIf PadCalls.Exists(k) Then",
                               "\t\t\tFor Each c In PadCalls(k)",
                               "\t\t\t\tSet f = c(0) : f c(1), chg(ii, 1)",
                               "\t\t\tNext",
                               "\t\tEnd If",
                               "\tNext",
                               "End Sub",
                               "Sub PadLampSet(o, v)   ' 0 off, 1 on, more: a lit RGB insert's colour",
                               "\tOn Error Resume Next",
                               "\tIf v > 1 Then",
                               // PAD-1714: a GI bulb the machine tints (Rush's red, white and blue strings) keeps
                               // its own colours to go back to when the game's GI is plain white again (1)
                               "\t\tIf Not PadLampHome.Exists(o.Name) Then PadLampHome.Add o.Name, Array(CLng(o.Color), CLng(o.ColorFull))",
                               "\t\tIf CLng(o.ColorFull) <> v Then o.ColorFull = v : o.Color = PadDim(v)",
                               "\t\tIf o.State <> 1 Then o.State = 1",
                               "\tElse",
                               "\t\tIf v = 1 And PadLampHome.Exists(o.Name) Then o.Color = PadLampHome(o.Name)(0) : o.ColorFull = PadLampHome(o.Name)(1) : PadLampHome.Remove o.Name",
                               "\t\tIf o.State <> v Then o.State = v",
                               "\tEnd If",
                               "End Sub",
                               "Function PadDim(v)   ' the light's Color beside ColorFull, as the table's SetLightColor makes it"});
        out.push_back(had_(g.had, "PadFullColour") ? "\tPadDim = v"
                                                   : "\tPadDim = RGB((v And 255) \\ 14, ((v \\ 256) And 255) \\ 14, ((v \\ 65536) And 255) \\ 14)");
        out.insert(out.end(), {"End Function",
                               "Sub PadReassertLamps   ' the machine's last word on every mapped light, again",
                               "\tDim k, o",
                               "\tFor Each k In PadLampState.Keys",
                               "\t\tIf PadLamps.Exists(k) Then",
                               "\t\t\tFor Each o In PadLamps(k) : PadLampSet o, PadLampState(k) : Next",
                               "\t\tEnd If",
                               "\tNext",
                               "\tFor Each o In PadDark",
                               "\t\tIf o.State <> 0 Then o.State = 0",
                               "\tNext",
                               "End Sub",
                               "Sub PadDumpLamps(path)   ' the test hook's `lamps <file>`: every mapped light's state",
                               "\tDim fso, f, k, o",
                               "\tSet fso = CreateObject(\"Scripting.FileSystemObject\")",
                               "\tSet f = fso.CreateTextFile(path & \".tmp\", True)",
                               "\tFor Each k In PadLamps.Keys",
                               "\t\tFor Each o In PadLamps(k) : f.WriteLine k & \" \" & o.Name & \" \" & o.State : Next",
                               "\tNext",
                               "\tf.Close",
                               "\tIf fso.FileExists(path) Then fso.DeleteFile path",
                               "\tfso.MoveFile path & \".tmp\", path",
                               "End Sub"});
    }
    for (auto& [name, args] : g.quiet) out.push_back("Sub " + name + args + " : End Sub   ' UnSpike: quiet; the machine runs this now");
    // ---- saucers
    // PAD-1622: a kicker taking the ball takes it off the table's ramp-roll list first
    const string off = had_(g.had, "WireRampOff") ? "WireRampOff : " : "";
    for (auto& [k, sp] : saucers) {
        const json::Value& s = *sp;
        // an entry opto the ball passes on its way in (PAD-910: Rush's side scoop)
        const string enter = truthy(s.get("enter"), false) ? "vpmTimer.PulseSw " + S(1000 + s["enter"].i()) : "";
        const int dir = s["dir"].i(), power = s["power"].i();
        const bool kf = truthy(s.get("kick_from"), false);
        const string kick_from = s["kick_from"].str;
        // PAD-1933: a ball that finds the lane full leaves the way the coil kicks one, at the
        // stack's KickZ too (John Wick's VUK lifts the ball onto the right wire)
        const string kickz = truthy(s.get("kickz"), false)
                                 ? ", " + (s["kickz"].type == json::Value::Number ? py_num(s["kickz"].num) : s["kickz"].str) : "";
        if (truthy(s.get("stack"), false)) {
            // a full lane: the ball has nowhere to stop and rolls back out
            Strs full = kf ? Strs{"\t\t" + off + "Me.DestroyBall : vpmCreateBall " + kick_from, fmt("\t\t%s.Kick %d, %d", kick_from.c_str(), dir, power) + kickz}
                           : Strs{fmt("\t\tMe.Kick %d, %d", dir, power)};
            out.push_back("Sub " + k + "_Hit");
            if (!enter.empty()) out.push_back("\t" + enter);
            out.push_back("\tIf bs" + k + ".Balls >= " + S(1 + (long long)s["stack"].size()) + " Then");
            for (auto& f : full) out.push_back(f);
            out.insert(out.end(), {"\t\tExit Sub", "\tEnd If",
                                   "\t" + off + "bs" + k + ".AddBall Me : PlaySoundAt \"fx_kicker_enter\", " + k + fx(k + "_Hit")});
            if (truthy(s.get("held_ms"), false))  // the post is down: it rolls on through
                out.push_back("\tIf PadHeld" + k + " And Not PadHeld" + k + "Run Then PadHeld" + k + "_Next");
            out.push_back("End Sub");
        } else if (s.get("lift") && !s["lift"].is_null()) {
            // PAD-1094: a kicker the ball cannot be kicked out of from where it rests (Aerosmith's
            // elevator): the coil lifts the ball it holds to `lift` first, as the table's own eject
            const string lift = s["lift"].type == json::Value::Number ? py_num(s["lift"].num) : s["lift"].str;
            out.insert(out.end(), {"Dim PadLiftBall" + k,
                                   "Sub " + k + "_Hit : Set PadLiftBall" + k + " = ActiveBall : " + (enter.empty() ? "" : enter + " : ") + off + "bs" + k +
                                       ".AddBall Me : PlaySoundAt \"fx_kicker_enter\", " + k + fx(k + "_Hit") + " : End Sub",
                                   "Sub PadLift" + k + "_Sol(e)", "\tIf e Then", "\t\tOn Error Resume Next",
                                   "\t\tIf bs" + k + ".Balls > 0 Then PadLiftBall" + k + ".Z = " + lift, "\t\tOn Error Goto 0", "\tEnd If",
                                   "\tbs" + k + ".SolOut e", "End Sub"});
        } else {
            out.push_back("Sub " + k + "_Hit : " + (enter.empty() ? "" : enter + " : ") + off + "bs" + k + ".AddBall Me : PlaySoundAt \"fx_kicker_enter\", " + k +
                          fx(k + "_Hit") + " : End Sub");
        }
        for (auto& [f, fs] : entries(s["feeders"])) {
            // PAD-952: another hole into the same lane, its own entry opto, then the lane's stack
            const string fenter = truthy(fs->get("enter"), false) ? "vpmTimer.PulseSw " + S(1000 + (*fs)["enter"].i()) + " : " : "";
            const long long cap = 1 + (long long)s["stack"].size();
            const string full = kf ? fmt("%sMe.DestroyBall : vpmCreateBall %s : %s.Kick %d, %d", off.c_str(), kick_from.c_str(), kick_from.c_str(), dir, power) + kickz
                                   : fmt("Me.Kick %d, %d", dir, power);
            out.insert(out.end(), {"Sub " + f + "_Hit", "\t" + fenter + "If bs" + k + ".Balls >= " + S(cap) + " Then " + full + " : Exit Sub",
                                   "\t" + off + "bs" + k + ".AddBall Me : PlaySoundAt \"fx_kicker_enter\", " + f + fx(f + "_Hit"), "End Sub"});
        }
        if (truthy(s.get("held_ms"), false)) {
            // a lock POST (PAD-901): the game holds it down for as long as it wants balls out; a
            // ball each held_ms while the post stays down
            out.insert(out.end(), {"Dim PadHeld" + k + ", PadHeld" + k + "Run", "PadHeld" + k + " = False : PadHeld" + k + "Run = False",
                                   "Sub PadHeld" + k + "_Sol(e)", "\tPadHeld" + k + " = CBool(e)",
                                   "\tIf PadHeld" + k + " And Not PadHeld" + k + "Run Then PadHeld" + k + "_Next", "End Sub",
                                   "Sub PadHeld" + k + "_Next", "\tPadHeld" + k + "Run = False", "\tIf Not PadHeld" + k + " Then Exit Sub",
                                   "\tIf bs" + k + ".Balls = 0 Then Exit Sub", "\tbs" + k + ".ExitSol_On", "\tPadHeld" + k + "Run = True",
                                   "\tvpmTimer.AddTimer " + S(s["held_ms"].i()) + ", \"PadHeld" + k + "_Next '\"", "End Sub"});
        }
    }
    // ---- solenoids
    out.insert(out.end(), {"", "'---- the machine's coils (godzilla-style numbering: the map's small numbers)"});
    std::map<string, string> held;
    for (auto& [k, s] : saucers)
        if (truthy(s->get("held_ms"), false)) held["bs" + k + ".SolOut"] = "PadHeld" + k + "_Sol";
    for (auto& [k, s] : saucers)
        if (s->get("lift") && !(*s)["lift"].is_null() && !truthy(s->get("stack"), false)) held["bs" + k + ".SolOut"] = "PadLift" + k + "_Sol";
    for (auto& [num, s] : entries(m["solenoids"])) {
        string cb = (*s)["callback"].str;
        if (cb.empty()) continue;
        if (auto h = held.find(cb); h != held.end()) cb = h->second;
        const string name = (*s)["name"].str;
        if (auto* calls = g.dof.get("sol:" + num)) {
            out.insert(out.end(), {"Sub PadSol" + num + "(e)", "\t" + cb + " e", "\tIf e Then"});
            for (auto& c : *calls) out.push_back("\t\t" + c);
            out.insert(out.end(), {"\tEnd If", "End Sub", "SolCallback(" + num + ") = " + vb("PadSol" + num) + "          ' " + name});
        } else {
            out.push_back("SolCallback(" + num + ") = " + vb(cb) + "          ' " + name);
        }
    }
    for (auto& [name, f] : entries(m["switch_fakes"]))
        if (f->type == json::Value::Object && !(*f)["callback"].str.empty() && f->get("solenoid"))
            out.push_back("SolCallback(" + S((*f)["solenoid"].i()) + ") = " + vb((*f)["callback"].str) + "          ' " +
                          (f->get("name") ? (*f)["name"].str : name) + ", as the controller follows it");
    const json::Value& fdof = m["flipper_dof"];
    const string fflag = m["flipper_flag"].type == json::Value::Object ? m["flipper_flag"]["flag"].str : m["flipper_flag"].str;
    for (auto [cnst, sub] : flips) {
        auto arm = g.nfz.find(cnst);
        if (arm != g.nfz.end() && !arm->second.empty()) {
            // nFozzy's tricks (nfozzy_arming), armed as the table's key handler did:
            // FlipperActivate on the press, FlipperDeActivate on the release, each on its edge only
            // (a coil's level may come again unchanged), or the press flag itself for a table that
            // sets it (Hook); then the table's own flipper sub
            out.insert(out.end(), {"Sub PadNfz_" + cnst + "(e)", "\tIf CBool(e) Then"});
            for (auto& [b, p] : arm->second)
                out.push_back("\t\t" + (b.empty() ? p + " = 1" : "If " + p + " <> 1 Then FlipperActivate " + b + ", " + p));
            out.push_back("\tElse");
            for (auto& [b, p] : arm->second)
                out.push_back("\t\t" + (b.empty() ? p + " = 0" : "If " + p + " = 1 Then FlipperDeActivate " + b + ", " + p));
            out.insert(out.end(), {"\tEnd If", "\t" + sub + " e", "End Sub"});
            sub = "PadNfz_" + cnst;
        }
        if (!fflag.empty()) {
            out.insert(out.end(), {"Sub PadFlipOn_" + cnst + "(e)", "\tDim was : was = " + fflag, "\t" + fflag + " = True",
                                   "\t" + sub + " e", "\t" + fflag + " = was", "End Sub"});
            sub = "PadFlipOn_" + cnst;
        }
        if (fdof.get(cnst.c_str()) && cnst != "_") {
            const int d = fdof[cnst.c_str()].i();
            out.insert(out.end(), {"Sub PadFlip_" + cnst + "(e)", "\t" + sub + " e",
                                   "\tOn Error Resume Next   ' a table without controller.vbs has no DOF",
                                   fmt("\tIf e Then PadDOF %d, 1, DOFFlippers Else PadDOF %d, 0, DOFFlippers", d, d), "End Sub"});
            sub = "PadFlip_" + cnst;
        }
        out.push_back("SolCallback(" + cnst + ") = " + vb(sub) + "          ' the machine's flipper coil");
    }
    // ---- test hook: %TEMP%\unspike_vpx_keys.txt, "down <key>" / "up <key>" / "lamps <file>" lines
    out.insert(out.end(), {"", "Sub PadTestTimer_Timer", "\tOn Error Resume Next"});
    if (lamps) out.push_back("\tPadTick = PadTick + 1 : If PadTick Mod 5 = 0 Then PadReassertLamps");
    out.insert(out.end(), {"\tDim fso, p, f, parts",
                           "\tSet fso = CreateObject(\"Scripting.FileSystemObject\")",
                           "\tp = fso.GetSpecialFolder(2) & \"\\unspike_vpx_keys.txt\"",
                           "\tIf Not fso.FileExists(p) Then Exit Sub",
                           "\tSet f = fso.OpenTextFile(p, 1)",
                           "\tDo While Not f.AtEndOfStream",
                           "\t\tparts = Split(Trim(f.ReadLine), \" \")",
                           "\t\tIf UBound(parts) = 1 Then",
                           "\t\t\tIf parts(0) = \"down\" Then Table1_KeyDown CInt(parts(1))",
                           "\t\t\tIf parts(0) = \"up\" Then Table1_KeyUp CInt(parts(1))",
                           "\t\t\tIf parts(0) = \"lamps\" Then PadDumpLamps parts(1)",
                           "\t\tEnd If",
                           "\tLoop",
                           "\tf.Close",
                           "\tfso.DeleteFile p",
                           "End Sub", ""});
    out.push_back(has_items(m["extra_vbs"].str, g.names));
    return join(out, "\n") + "\n";
}

// what this port does not do: a map asking for it is refused
string unsupported(const json::Value& m) {
    if (truthy(m.get("test_shoot"), false)) return "the map's `test_shoot` (a generated test table's shooter)";
    for (auto& [name, s] : entries(m["switches"])) {
        const string ev = event_of(*s);
        if (ev != "hit" && ev != "hold" && ev != "spin" && ev != "pass" && ev != "slingshot" && ev != "latch" && ev != "drop")
            return "switch " + name + "'s event " + ev;
    }
    return "";
}

// the flipper objects `sub` turns up (`X.RotateToEnd`, `X.Fire`), and those of the subs it
// hands on to (vpxshadow.py's bats_moved)
std::set<string> bats_moved(const Strs& lines, const string& sub, std::set<string>& seen) {
    std::set<string> bats;
    if (sub.empty() || seen.count(lower(sub))) return bats;
    seen.insert(lower(sub));
    const std::regex start("^\\s*(?:Public\\s+|Private\\s+)?Sub\\s+" + rx_escape(sub) + "\\b", RI);
    static const std::regex bat(R"((\w+)\.(?:RotateToEnd|Fire)\b)", RI), call(R"((?:^|:|\bThen\b|\bElse\b)\s*(\w+)(?=\s|$))", RI),
        end_sub(R"((?:^|:)\s*End\s+Sub\b)", RI);
    std::set<string> calls;
    bool inside = false;
    for (string ln : lines) {
        if (!inside) {
            std::smatch mo;
            inside = std::regex_search(ln, mo, start, CONT);
            if (!inside) continue;
            ln = ln.substr(size_t(mo.length(0)));
        }
        // code only: a comment names bats too (Rollercoaster Tycoon VPW's
        // `RightFlipper1.RotateToEnd 'rightflipper.rotatetoend`)
        ln = code_of(ln);
        for (auto it = std::sregex_iterator(ln.begin(), ln.end(), bat); it != std::sregex_iterator(); ++it) bats.insert(lower((*it)[1].str()));
        for (auto it = std::sregex_iterator(ln.begin(), ln.end(), call); it != std::sregex_iterator(); ++it) calls.insert((*it)[1].str());
        if (std::regex_search(ln, end_sub)) break;
    }
    for (auto& c : calls)
        if (has_sub(lines, c))
            for (auto& b : bats_moved(lines, c, seen)) bats.insert(b);
    return bats;
}

// ---- nFozzy's flipper tricks, armed from the machine's flipper coils (vpxshadow.py's nfozzy_arming)

// the code of `sub` and of every sub of the script it hands on to, comments stripped (the walk
// bats_moved makes)
void sub_chain(const Strs& lines, const string& sub, std::set<string>& seen, Strs& body) {
    if (sub.empty() || seen.count(lower(sub))) return;
    seen.insert(lower(sub));
    const std::regex start("^\\s*(?:Public\\s+|Private\\s+)?Sub\\s+" + rx_escape(sub) + "\\b", RI);
    static const std::regex call(R"((?:^|:|\bThen\b|\bElse\b)\s*(\w+)(?=\s|$))", RI), end_sub(R"((?:^|:)\s*End\s+Sub\b)", RI);
    std::set<string> calls;
    bool inside = false;
    for (string ln : lines) {
        if (!inside) {
            std::smatch mo;
            inside = std::regex_search(ln, mo, start, CONT);
            if (!inside) continue;
            ln = ln.substr(size_t(mo.length(0)));
        }
        ln = code_of(ln);
        body.push_back(ln);
        for (auto it = std::sregex_iterator(ln.begin(), ln.end(), call); it != std::sregex_iterator(); ++it) calls.insert((*it)[1].str());
        if (std::regex_search(ln, end_sub)) break;
    }
    for (auto& c : calls)
        if (has_sub(lines, c)) sub_chain(lines, c, seen, body);
}

// a call of nFozzy's FlipperActivate as a statement: its bat and press flag
const std::regex& nfz_arm_re() {
    static const std::regex r(R"((?:^|:|\bThen\b|\bElse\b)\s*(?:Call\s+)?FlipperActivate\s*\(?\s*(\w+)\s*,\s*(\w+))", RI);
    return r;
}
// a press flag set straight in a key handler (Hook: `If keycode = LeftFlipperKey Then LFPress = 1`)
const std::regex& nfz_flag_re() {
    static const std::regex r(R"((?:^|:|\bThen\b|\bElse\b)\s*(\w*F\w*Press\w*)\s*=\s*1\b)", RI);
    return r;
}

// the table's own arming, as its key handler does it: key (lower case) -> [(bat, press)], from
// the FlipperActivate calls under each key in its KeyDown sub (Table1_KeyDown, renamed `_orig` by
// now, or a table's own name: Tommy_KeyDown), and ("", press) for a press flag it sets itself
std::map<string, std::vector<std::pair<string, string>>> nfz_key_pairs(const Strs& lines) {
    std::map<string, std::vector<std::pair<string, string>>> out;
    static const std::regex start(R"(^\s*(?:Public\s+|Private\s+)?Sub\s+\w+_KeyDown(?:_orig)?\b)", RI),
        end_sub(R"((?:^|:)\s*End\s+Sub\b)", RI),
        // the key a line is about: `If keycode = LeftFlipperKey`, `Case LeftFlipperKey`, or a key of
        // the table's own (Harlem Globetrotters' KeyUpperLeft)
        key(R"((?:\bkeycode\s*=\s*|^\s*Case\s+)(\w+))", RI);
    string cur;
    bool inside = false;
    for (auto& ln : lines) {
        if (!inside) {
            inside = std::regex_search(ln, start);
            cur.clear();
            continue;
        }
        const string code = code_of(ln);
        if (std::regex_search(code, end_sub)) {
            inside = false;
            continue;
        }
        std::smatch k;
        if (std::regex_search(code, k, key)) cur = lower(k[1].str());
        std::vector<std::pair<string, string>> found;
        for (auto it = std::sregex_iterator(code.begin(), code.end(), nfz_arm_re()); it != std::sregex_iterator(); ++it)
            found.push_back({(*it)[1].str(), (*it)[2].str()});
        for (auto it = std::sregex_iterator(code.begin(), code.end(), nfz_flag_re()); it != std::sregex_iterator(); ++it)
            found.push_back({string(), (*it)[1].str()});
        if (cur.empty()) continue;
        for (auto& bp : found) {
            auto& pr = out[cur];
            if (std::none_of(pr.begin(), pr.end(), [&](auto& x) { return lower(x.second) == lower(bp.second); })) pr.push_back(bp);
        }
    }
    return out;
}

// An nFozzy table arms end-of-stroke torque, live catch and the cradle check (FlipperTricks)
// through the press flags (LFPress, RFPress) its FlipperActivate / FlipperDeActivate set, and
// many tables call those from their own key handler, beside their SolLFlipper. A table the
// machine flips never reaches that handler for the flipper keys, so the tricks never arm. This
// arms them from the machine's coils, from the table's own code: for each coil, the
// `FlipperActivate <bat>, <press>` pairs whose bat the coil's flipper sub moves (through nFozzy's
// `LF.Object = LeftFlipper` too), else, for a lower flipper, those its key handler arms under that
// coil's button. A map names them with `"nfozzy_arm": {"sLLFlipper": [["LeftFlipper", "LFPress"]]}`,
// or turns this off with `"nfozzy_arm": false`. Left alone: a table without nFozzy, and a flipper
// whose sub (or a sub it calls) arms already.
NfzArm nfozzy_arming(const json::Value& m, const std::map<string, bool>& had, const Strs& lines, Strs& rep) {
    NfzArm arm;
    const json::Value* want = m.get("nfozzy_arm");
    if (want && want->type == json::Value::Bool && !want->b) return arm;
    if (!(has_sub(lines, "FlipperActivate") && has_sub(lines, "FlipperDeactivate"))) return arm;
    const Strs extra = split_lines(m["extra_vbs"].str);
    const auto flips = flipper_subs(m, had);
    auto in_flips = [&](const string& c) {
        return std::any_of(flips.begin(), flips.end(), [&](auto& f) { return f.first == c; });
    };
    if (want && want->type == json::Value::Object) {
        Strs said;
        for (auto& [c, v] : want->obj) {
            if (!in_flips(c) || v.size() == 0) continue;
            Strs bps;
            for (auto& p : v.arr) {
                arm[c].push_back({p[0].str, p[1].str});
                bps.push_back(p[0].str + "/" + p[1].str);
            }
            said.push_back(c + ": " + join(bps, ", "));
        }
        if (!arm.empty()) rep.push_back("flippers: nFozzy's tricks armed from the machine's coils, as the map names them (" + join(said, "; ") + ")");
        return arm;
    }
    std::map<string, std::pair<string, string>> pairs;  // bat (lower case) -> (bat, press)
    std::map<string, string> alias;                     // nFozzy's polarity object -> its flipper
    // `LF.SetObjects "LF", LeftFlipper, TriggerLF` (newer), `LF.Object = LeftFlipper` (older)
    static const std::regex al(R"(^\s*(\w+)\.(?:SetObjects\s+"\w*"\s*,\s*(\w+)|Object\s*=\s*(\w+)\s*$))", RI);
    for (auto& ln : lines) {
        const string code = code_of(ln);
        for (auto it = std::sregex_iterator(code.begin(), code.end(), nfz_arm_re()); it != std::sregex_iterator(); ++it)
            pairs.insert({lower((*it)[1].str()), {(*it)[1].str(), (*it)[2].str()}});
        std::smatch a;
        if (std::regex_search(code, a, al, CONT)) alias[lower(a[1].str())] = lower(a[2].matched ? a[2].str() : a[3].str());
    }
    const auto keyed = nfz_key_pairs(lines);
    Strs both = lines;
    both.insert(both.end(), extra.begin(), extra.end());
    std::map<string, Strs> chains;
    std::map<string, std::set<string>> moved;
    for (auto& [c, s] : flips) {
        std::set<string> seen, seen2;
        sub_chain(both, s, seen, chains[c]);
        for (auto& b : bats_moved(both, s, seen2)) {
            auto f = alias.find(b);
            moved[c].insert(f != alias.end() ? f->second : b);
        }
    }
    auto armed = [](const Strs& body, const string& press) {
        static const std::regex act(R"(\bFlipperActivate\b)", RI);
        const std::regex flag("(?:^|:|\\bThen\\b|\\bElse\\b)\\s*" + (press.empty() ? string(R"(\w*F\w*Press\w*)") : rx_escape(press)) +
                                  "\\s*=\\s*1\\b",
                              RI);
        for (auto& b : body)
            if (std::regex_search(b, act)) return true;
        for (auto& b : body)
            if (std::regex_search(b, flag)) return true;
        return false;
    };
    Strs unplaced;
    for (auto& [c, s] : flips) {
        if (armed(chains[c], "")) continue;
        std::vector<std::pair<string, string>> got;
        for (auto& b : moved[c])  // sorted, as Python's sorted(moved[const])
            if (pairs.count(b)) got.push_back(pairs[b]);
        if (got.empty() && (c == "sLLFlipper" || c == "sLRFlipper")) {
            // else what the key handler arms under this coil's button, but not a bat another coil's
            // sub moves (an upper flipper on its own coil)
            std::set<string> others;
            for (auto& [c2, s2] : flips)
                if (c2 != c) others.insert(moved[c2].begin(), moved[c2].end());
            auto k = keyed.find(c == "sLLFlipper" ? "leftflipperkey" : "rightflipperkey");
            if (k != keyed.end())
                for (auto& bp : k->second)
                    if (bp.first.empty() || !others.count(lower(bp.first))) got.push_back(bp);
        }
        got.erase(std::remove_if(got.begin(), got.end(), [&](auto& bp) { return armed(chains[c], bp.second); }), got.end());
        if (!got.empty()) arm[c] = got;
        else if (!pairs.empty() || !keyed.empty()) unplaced.push_back(c);
    }
    bool any_keyed = false, any_armed = false;
    for (auto& [k, v] : keyed) any_keyed |= !v.empty();
    for (auto& [c, b] : chains) any_armed |= armed(b, "");
    if (pairs.empty() && !any_keyed && !any_armed)
        rep.push_back("nfozzy: the table has FlipperActivate but never calls it, before the patch or after: its flipper tricks are not armed");
    if (!arm.empty()) {
        Strs said;
        for (auto& [c, s] : flips) {
            auto a = arm.find(c);
            if (a == arm.end()) continue;
            Strs bps;
            for (auto& [b, p] : a->second) bps.push_back((b.empty() ? string("flag") : b) + "/" + p);
            said.push_back(c + ": " + join(bps, ", "));
        }
        rep.push_back("flippers: nFozzy's tricks armed from the machine's coils (" + join(said, "; ") + ")");
    }
    Strs low_unplaced;
    for (auto& c : unplaced)
        if (c == "sLLFlipper" || c == "sLRFlipper") { low_unplaced = unplaced; break; }
    if (!low_unplaced.empty())
        rep.push_back("WARNING: nFozzy: no FlipperActivate pair found for " + join(unplaced, ", ") + "; name them in the map's `nfozzy_arm`");
    return arm;
}

// PAD-992: the objects `PlaySoundAt "...", <obj>` in the map's own code names that have no
// position (a wall, ramp or rubber): JP's PlaySoundAt reads the object's .x
Strs sounds_at_shapes(const string& script, const std::map<string, string>& shapes) {
    static const std::regex re(R"x(PlaySoundAt\s+"[^"]*"\s*,\s*(\w+))x", RI);
    std::set<string> found;
    for (auto it = std::sregex_iterator(script.begin(), script.end(), re); it != std::sregex_iterator(); ++it) {
        auto f = shapes.find(lower((*it)[1].str()));
        if (f != shapes.end()) found.insert(f->second);
    }
    return Strs(found.begin(), found.end());
}

// the switches and lights the table has no object for are left out (a light named bare in
// PadLampsInit that the table lacks would stop the whole script)
// A lamp marked `optional` (a light only some copies of the table add, PAD-1994) goes as quietly:
// it is not in the returned list.
Strs drop_missing_lights(json::Value& m, const std::set<string>& names) {
    Strs gone;
    std::set<string> low, quiet;
    for (auto& [k, v] : m.obj) {
        if (k != "lamps") continue;
        for (auto& [n, e] : v.obj)
            if (n != "_" && !names.count(lower(n))) {
                gone.push_back(n);
                low.insert(lower(n));
                if (truthy(e.get("optional"), false)) quiet.insert(lower(n));
            }
    }
    for (auto& d : m["dark"].arr)
        if (!names.count(lower(d.str)) && !low.count(lower(d.str))) {
            gone.push_back(d.str);
            low.insert(lower(d.str));
        }
    if (gone.empty()) return gone;
    for (auto& [k, v] : m.obj) {
        if (k == "lamps")
            v.obj.erase(std::remove_if(v.obj.begin(), v.obj.end(), [&](auto& e) { return low.count(lower(e.first)) > 0; }), v.obj.end());
        if (k == "dark")
            v.arr.erase(std::remove_if(v.arr.begin(), v.arr.end(), [&](auto& e) { return low.count(lower(e.str)) > 0; }), v.arr.end());
    }
    gone.erase(std::remove_if(gone.begin(), gone.end(), [&](const string& n) { return quiet.count(lower(n)) > 0; }), gone.end());
    return gone;
}

Bytes i32(int32_t v) { return Bytes(reinterpret_cast<const char*>(&v), 4); }
Bytes f32(float v) { return Bytes(reinterpret_cast<const char*>(&v), 4); }
Bytes name_bytes(const string& v, bool sign) {  // a name as VPX keeps one: its length, then its bytes
    const uint32_t n = uint32_t(v.size());
    return (sign ? i32(int32_t(n)) : Bytes(reinterpret_cast<const char*>(&n), 4)) + v;
}
// a map's field value (item_fields, a retrofit's `fields`): a float as a float, an int (or a
// bool) as an int, a list as that many floats, a string as a name
Bytes field_bytes(const json::Value& v) {
    if (v.type == json::Value::Array) {
        Bytes o;
        for (auto& x : v.arr) o += f32(float(x.d()));
        return o;
    }
    if (v.type == json::Value::String) return name_bytes(v.str, true);
    if (v.type == json::Value::Bool) return i32(v.b ? 1 : 0);
    return v.flt ? f32(float(v.num)) : i32(int32_t(v.num));
}
std::map<string, Bytes> fields_of(const json::Value& f) {
    std::map<string, Bytes> o;
    for (auto& [tag, v] : f.obj) o[tag] = field_bytes(v);
    return o;
}
std::vector<std::pair<double, double>> points_of(const json::Value& shape) {
    std::vector<std::pair<double, double>> o;
    for (auto& p : shape.arr) o.push_back({p[0].d(), p[1].d()});
    return o;
}

// PAD-1904: a trigger's drag points in the order Visual Pinball's editor draws them. One drawn
// the other way round lets a ball in and out over and over as it crosses the edge (John Wick's
// car nose sent CAR FRONT OPTO 14 times a shot): same points, turned round when they run that way
std::vector<std::pair<double, double>> trigger_winding(std::vector<std::pair<double, double>> pts) {
    const size_t n = pts.size();
    double area = 0;
    for (size_t i = 0; i < n; i++) area += pts[i].first * pts[(i + 1) % n].second - pts[(i + 1) % n].first * pts[i].second;
    if (area > 0) std::reverse(pts.begin(), pts.end());
    return pts;
}

// PAD-1331: a Light's drag points as a regular polygon about its centre whose inscribed circle
// is its falloff, so its halo fades out instead of stopping at a boxy outline
Bytes round_light(const Bytes& data, const ItemInfo& ii, string& err) {
    int n = 0, depth = 0;
    float radius = 0;
    for (auto& r : item_records(data, 4)) {
        if (r.tag == "DPNT") { depth++; n++; }
        else if (r.tag == "ENDB" && depth) depth--;
        else if (r.tag == "RADI" && depth == 0 && r.payload.size() >= 4) memcpy(&radius, r.payload.data(), 4);
    }
    if (n < 3 || radius == 0 || !ii.has_pos) {
        err = ii.name + " is not a light with an outline and a falloff";
        return {};
    }
    const double pi = 3.14159265358979323846, r = double(radius) / std::cos(pi / n);
    std::vector<std::pair<double, double>> pts;
    for (int k = 0; k < n; k++) pts.push_back({double(ii.x) + r * std::cos(2 * pi * k / n), double(ii.y) + r * std::sin(2 * pi * k / n)});
    return reshape_item(data, pts, err);
}

// a zlib stream of stored (uncompressed) blocks: what a primitive's mesh records hold, and
// Visual Pinball inflates any valid zlib stream
Bytes zlib_stored(const Bytes& d) {
    Bytes o = "\x78\x01";
    size_t i = 0;
    do {
        const size_t n = std::min<size_t>(65535, d.size() - i);
        o += char(i + n == d.size() ? 1 : 0);
        o += char(n & 255);
        o += char(n >> 8);
        o += char(~n & 255);
        o += char((~n >> 8) & 255);
        o += d.substr(i, n);
        i += n;
    } while (i < d.size());
    uint32_t a = 1, b = 0;
    for (unsigned char c : d) { a = (a + c) % 65521; b = (b + a) % 65521; }
    const uint32_t ad = b << 16 | a;
    for (int k = 3; k >= 0; k--) o += char(ad >> (8 * k) & 255);
    return o;
}
// PAD-1392: a drop target's box as a primitive's mesh (x, y, z, normal, u, v per vertex, WORD
// indices), the face towards the player showing the target's picture face
void drop_target_mesh(Bytes& verts, Bytes& idx, int& nv, int& ni) {
    const float x = 0.525f, y = 0.175f, z0 = 0.135f, z1 = 1.735f;
    const float fu0 = 0.0035f, fu1 = 0.8274f, fvt = 0.2281f, fvb = 0.8545f;
    const float su0 = 0.05f, su1 = 0.75f, sv0 = 0.02f, sv1 = 0.18f;
    struct Face { float n[3]; float c[4][3]; bool face; };
    const Face faces[] = {
        {{0, 1, 0}, {{-x, y, z0}, {x, y, z0}, {x, y, z1}, {-x, y, z1}}, true},
        {{0, -1, 0}, {{x, -y, z0}, {-x, -y, z0}, {-x, -y, z1}, {x, -y, z1}}, false},
        {{1, 0, 0}, {{x, y, z0}, {x, -y, z0}, {x, -y, z1}, {x, y, z1}}, false},
        {{-1, 0, 0}, {{-x, -y, z0}, {-x, y, z0}, {-x, y, z1}, {-x, -y, z1}}, false},
        {{0, 0, 1}, {{-x, y, z1}, {x, y, z1}, {x, -y, z1}, {-x, -y, z1}}, false},
    };
    verts.clear();
    idx.clear();
    std::vector<uint16_t> ix;
    for (auto& f : faces) {
        const float uvf[4][2] = {{fu0, fvb}, {fu1, fvb}, {fu1, fvt}, {fu0, fvt}};
        const float uvs[4][2] = {{su0, sv1}, {su1, sv1}, {su1, sv0}, {su0, sv0}};
        const uint16_t base = uint16_t(verts.size() / 32);
        for (int k = 0; k < 4; k++) {
            const float v[8] = {f.c[k][0], f.c[k][1], f.c[k][2], f.n[0], f.n[1], f.n[2], f.face ? uvf[k][0] : uvs[k][0], f.face ? uvf[k][1] : uvs[k][1]};
            verts.append(reinterpret_cast<const char*>(v), sizeof v);
        }
        const float* a = f.c[0];
        const float* b = f.c[1];
        const float* c = f.c[2];
        const double cr[3] = {double(b[1] - a[1]) * (c[2] - a[2]) - double(b[2] - a[2]) * (c[1] - a[1]),
                              double(b[2] - a[2]) * (c[0] - a[0]) - double(b[0] - a[0]) * (c[2] - a[2]),
                              double(b[0] - a[0]) * (c[1] - a[1]) - double(b[1] - a[1]) * (c[0] - a[0])};
        int tri[6] = {0, 1, 2, 0, 2, 3};
        if (cr[0] * f.n[0] + cr[1] * f.n[1] + cr[2] * f.n[2] < 0) {
            const int t2[6] = {0, 2, 1, 0, 3, 2};
            std::copy(t2, t2 + 6, tri);
        }
        for (int t : tri) ix.push_back(uint16_t(base + t));
    }
    idx.assign(reinterpret_cast<const char*>(ix.data()), ix.size() * 2);
    nv = int(verts.size() / 32);
    ni = int(ix.size());
}
// PAD-1392: primitive `src` remade as drop target `look` standing - its picture, material, size,
// place and turn - named `name`: shown, drawn every frame, no collision, so a script can slide it
Bytes target_primitive(const Bytes& src, const Bytes& look, const string& name, string& err) {
    std::map<string, Bytes> rec, prim;
    for (auto& r : item_records(look, 4)) rec.emplace(r.tag, r.payload);
    for (auto& r : item_records(src, 4)) prim.emplace(r.tag, r.payload);
    for (const char* t : {"VPOS", "VSIZ", "IMAG", "MATR", "ROTZ"})
        if (!rec.count(t)) { err = name + ": the drop target has no " + t; return {}; }
    for (const char* t : {"VPOS", "VSIZ"})
        if (!prim.count(t)) { err = name + ": the primitive has no " + t; return {}; }
    Bytes vb, ib;
    int nv, ni;
    drop_target_mesh(vb, ib, nv, ni);
    const Bytes cx = zlib_stored(vb), ci = zlib_stored(ib);
    std::map<string, Bytes> f = {
        {"VPOS", rec["VPOS"].substr(0, 12) + prim["VPOS"].substr(std::min<size_t>(12, prim["VPOS"].size()))},
        {"VSIZ", rec["VSIZ"].substr(0, 12) + prim["VSIZ"].substr(std::min<size_t>(12, prim["VSIZ"].size()))},
        {"IMAG", rec["IMAG"]}, {"MATR", rec["MATR"]},
        {"M3VN", i32(nv)}, {"M3CY", i32(int32_t(cx.size()))}, {"M3CX", cx},
        {"M3FN", i32(ni)}, {"M3CJ", i32(int32_t(ci.size()))}, {"M3CI", ci},
        {"TVIS", i32(1)}, {"STRE", i32(0)}, {"CLDR", i32(0)}, {"ISTO", i32(1)}, {"U3DM", i32(1)}, {"HTEV", i32(0)},
        {"ADDB", i32(0)}, {"EBFC", i32(0)}, {"REEN", i32(0)}};
    for (int k = 0; k < 9; k++) f["RTV" + S(k)] = f32(0);
    f["RTV2"] = rec["ROTZ"];
    return set_fields(clone_item(src, name, 0, 0), f, err);
}

bool retrofit_items(const Table& t, const json::Value& m, std::vector<Bytes>& items, string& err) {
    std::map<string, std::pair<string, const Bytes*>> by_name;
    std::map<string, const Bytes*> first;
    for (auto& d : t.items) {
        const ItemInfo ii = item_info(d);
        by_name[lower(ii.name)] = {ii.kind, &d};
        first.emplace(ii.kind, &d);
    }
    // the clone is only a template: any object of the kind does when the named one is missing
    auto source = [&](const string& name, const char* kind) -> const Bytes* {
        auto it = by_name.find(lower(name));
        if (it != by_name.end() && it->second.first == kind) return it->second.second;
        auto f = first.find(kind);
        if (f == first.end()) {
            err = string("the table has no ") + kind + " to copy for " + name;
            return nullptr;
        }
        return f->second;
    };
    // a clone that must be there, of that kind
    auto named = [&](const string& name, const string& kind, const string& what) -> const Bytes* {
        auto it = by_name.find(lower(name));
        if (it == by_name.end() || it->second.first != kind) {
            err = what + ": the table has no " + kind + " named " + name + " to copy";
            return nullptr;
        }
        return it->second.second;
    };
    const auto& rl = m["retrofit_lights"];
    for (auto& [name, v] : entries(rl["lights"])) {
        const Bytes* src = source(v->get("clone") ? (*v)["clone"].str : rl["clone"].str, "Light");
        if (!src) return false;
        Bytes item = clone_item(*src, name, (*v)["at"][0].d(), (*v)["at"][1].d());
        // PAD-1362: `fields` and `round` give the copy a look of its own
        if (truthy(v->get("fields"), false) && (item = set_fields(item, fields_of((*v)["fields"]), err)).empty()) return false;
        if (truthy(v->get("round"), false)) {
            // the centre exactly as the map gives it (vpxshadow.py passes `at` unrounded)
            int n = 0, depth = 0;
            float radius = 0;
            for (auto& r : item_records(item, 4)) {
                if (r.tag == "DPNT") { depth++; n++; }
                else if (r.tag == "ENDB" && depth) depth--;
                else if (r.tag == "RADI" && depth == 0 && r.payload.size() >= 4) memcpy(&radius, r.payload.data(), 4);
            }
            if (n < 3 || radius == 0) { err = name + " is not a light with an outline and a falloff"; return false; }
            const double pi = 3.14159265358979323846, r = double(radius) / std::cos(pi / n);
            const double cx = (*v)["at"][0].d(), cy = (*v)["at"][1].d();
            std::vector<std::pair<double, double>> pts;
            for (int k = 0; k < n; k++) pts.push_back({cx + r * std::cos(2 * pi * k / n), cy + r * std::sin(2 * pi * k / n)});
            if ((item = reshape_item(item, pts, err)).empty()) return false;
        }
        items.push_back(item);
    }
    // PAD-922: a switch where the table has no object - a Trigger cloned from `clone`, given its
    // own `shape` (drag points), switched on, drawn as nothing, on the playfield or the ramp
    // `surface` names; `radius` is the reach of a cvpmMagnet built on it
    for (auto& [name, v] : entries(m["retrofit_triggers"])) {
        const Bytes* src = source((*v)["clone"].str, "Trigger");
        if (!src) return false;
        const string surf = (*v)["surface"].str;
        if (!surf.empty()) {
            auto it = by_name.find(lower(surf));
            if (it == by_name.end() || (it->second.first != "Ramp" && it->second.first != "Wall")) {
                err = name + ": the table has no ramp or wall named " + surf;
                return false;
            }
        }
        std::map<string, Bytes> f = {{"EBLD", i32(1)}, {"SHAP", i32(0)}, {"SURF", name_bytes(surf, false)}};
        if (v->get("radius")) f["RADI"] = f32(float((*v)["radius"].d()));
        Bytes item = reshape_item(clone_item(*src, name, 0, 0), trigger_winding(points_of((*v)["shape"])), err);
        if (item.empty() || (item = set_fields(item, f, err)).empty()) return false;
        items.push_back(item);
    }
    // PAD-1392: a drop target's look on a primitive the script can move
    for (auto& [name, v] : entries(m["retrofit_targets"])) {
        const Bytes* src = source((*v)["clone"].str, "Primitive");
        if (!src) return false;
        const Bytes* look = named((*v)["look"].str, "HitTarget", name);
        if (!look) return false;
        Bytes item = target_primitive(*src, *look, name, err);
        if (item.empty()) return false;
        items.push_back(item);
    }
    // PAD-1431: a ramp the table has none of: a copy of one of its own along drag points of its own
    for (auto& [name, v] : entries(m["retrofit_ramps"])) {
        const Bytes* src = named((*v)["clone"].str, "Ramp", name);
        if (!src) return false;
        Bytes item = reshape_item(clone_item(*src, name, 0, 0), points_of((*v)["shape"]), err);
        if (item.empty()) return false;
        if (truthy(v->get("fields"), false) && (item = set_fields(item, fields_of((*v)["fields"]), err)).empty()) return false;
        items.push_back(item);
    }
    // PAD-1511: any other object the table lacks - a copy of its own `clone` of the `kind` given,
    // moved to `at` or laid along `shape`, given `fields`
    for (auto& [name, v] : entries(m["retrofit_items"])) {
        const Bytes* src = named((*v)["clone"].str, (*v)["kind"].str, name);
        if (!src) return false;
        Bytes item = v->get("shape") ? reshape_item(clone_item(*src, name, 0, 0), points_of((*v)["shape"]), err)
                                     : clone_item(*src, name, (*v)["at"][0].d(), (*v)["at"][1].d());
        if (item.empty()) return false;
        if (truthy(v->get("fields"), false) && (item = set_fields(item, fields_of((*v)["fields"]), err)).empty()) return false;
        items.push_back(item);
    }
    for (auto& [name, v] : entries(m["retrofit_timers"])) {
        const Bytes* src = source((*v)["clone"].str, "Timer");
        if (!src) return false;
        Bytes item = set_fields(clone_item(*src, name, 0, 0), {{"TMON", i32(1)}, {"TMIN", i32((*v)["interval_ms"].i())}}, err);
        if (item.empty()) return false;
        items.push_back(item);
    }
    return true;
}

// PAD-960: the table's own Plunger with its Auto Plunger box ticked (APLG), so PadAutoPlunge's
// Fire launches at full strength; GameItems are not in the MAC, so the stream is replaced
bool auto_plunger_item(const Table& t, const json::Value& m, std::map<string, Bytes>& streams, string& err) {
    const json::Value& p = m["plunger"];
    if (!truthy(p.get("auto_plunger"), false)) return true;
    for (size_t i = 0; i < t.items.size(); i++) {
        const ItemInfo ii = item_info(t.items[i]);
        if (lower(ii.name) != lower(p["autoplunge"].str)) continue;
        if (ii.kind != "Plunger") { err = ii.name + " is a " + ii.kind + ", not a Plunger"; return false; }
        Bytes d = set_fields(t.items[i], {{"APLG", i32(1)}}, err);
        if (d.empty()) return false;
        streams["GameItem" + S((long long)i)] = d;
        return true;
    }
    err = "the table has no plunger named " + p["autoplunge"].str;
    return false;
}

// PAD-982: the map's `item_fields`, the table's own objects given new field values, and its
// `round_lights` (PAD-1331); GameItems are not in the MAC, so each stream is replaced
// A name with a leading '?' may be absent: a variant of the table without that object
// (JAWS 50th's center post sleeve) is left as it is, reported, not refused.
bool item_fields(const Table& t, const json::Value& m, std::map<string, Bytes>& streams, Strs& rep, string& err) {
    std::map<string, const json::Value*> want;
    std::set<string> optional;
    for (auto& [k, v] : entries(m["item_fields"])) {
        string n = lower(k);
        if (!n.empty() && n[0] == '?') optional.insert(n = n.substr(n.find_first_not_of('?')));
        want.emplace(n, v);
    }
    std::set<string> rounds;
    for (auto& k : m["round_lights"].arr)
        if (k.str != "_") rounds.insert(lower(k.str));
    for (size_t i = 0; i < t.items.size(); i++) {
        const ItemInfo ii = item_info(t.items[i]);
        const string key = "GameItem" + S((long long)i);
        Bytes data = t.items[i];
        auto w = want.find(lower(ii.name));
        if (w != want.end()) {
            if ((data = set_fields(data, fields_of(*w->second), err)).empty()) return false;
            streams[key] = data;
            want.erase(w);
        }
        if (rounds.erase(lower(ii.name))) {
            Bytes r = round_light(data, ii, err);
            if (r.empty()) return false;
            streams[key] = r;
        }
    }
    for (auto& k : optional)
        if (want.erase(k)) rep.push_back("item_fields: the table has no " + k + " (optional), left as is");
    if (!want.empty() || !rounds.empty()) {
        std::set<string> left = rounds;
        for (auto& [k, v] : want) left.insert(k);
        err = "the table has no object named " + join(Strs(left.begin(), left.end()), ", ");
        return false;
    }
    return true;
}

}  // namespace

std::string pup_class(std::vector<std::string>& lines, std::vector<std::string>& rep, bool force) {
    return pup_stub(lines, rep, force);
}

bool patch_shadow(const Table& t, json::Value m, Patched& out, string& err) {
    const Bytes original = t.script();
    const string no = unsupported(m);
    if (!no.empty()) {
        err = "this table needs a part of the patcher UnSpike does not have yet: " + no;
        return false;
    }
    Strs& rep = out.report;
    std::set<string> names;
    Strs lightseqs;
    std::set<string> shapes;
    std::map<string, string> shape_names;
    for (auto& d : t.items) {
        const ItemInfo ii = item_info(d);
        names.insert(lower(ii.name));
        if (ii.kind == "LightSeq") lightseqs.push_back(ii.name);
        if (ii.kind == "Wall" || ii.kind == "Ramp" || ii.kind == "Rubber") {
            shapes.insert(lower(ii.name));
            shape_names[lower(ii.name)] = ii.name;
        }
    }
    std::sort(lightseqs.begin(), lightseqs.end());
    for (const json::Value* o : {&m["retrofit_triggers"], &m["retrofit_lights"]["lights"], &m["retrofit_targets"], &m["retrofit_items"]})
        for (auto& [k, v] : o->obj) names.insert(lower(k));
    const Strs unlit = drop_missing_lights(m, names);
    for (auto& [n, v] : entries(m["switches"]))
        if (!names.count(lower(n))) rep.push_back("WARNING: the table has no object named " + n);
    for (auto& [n, v] : entries(m["saucers"]))
        if (!names.count(lower(n))) rep.push_back("WARNING: the table has no object named " + n);
    for (auto& n : sounds_at_shapes(m["extra_vbs"].str, shape_names))
        rep.push_back("WARNING: a sound is played at " + n + ", which has no position (PlaySoundAt reads its .x)");

    Strs lines = split_lines(original);
    pulse_scripted_start(lines, m, rep);
    Calls dof = dof_calls(lines, m, shapes);
    for (auto& [name, s] : entries(m["switches"]))
        if (calls_orig(m, name))  // its own sub runs and fires them
            dof.v.erase(std::remove_if(dof.v.begin(), dof.v.end(),
                                       [&](auto& e) {
                                           const size_t us = e.first.rfind('_');
                                           return us != string::npos && e.first.substr(0, us) == name;
                                       }),
                        dof.v.end());
    const json::Value& plunger = m["plunger"];
    const bool has_plunger = truthy(m.get("plunger"), false);
    const string lane = plunger["lane_trigger"].str;
    if (has_plunger && calls_orig(m, lane))
        dof.v.erase(std::remove_if(dof.v.begin(), dof.v.end(), [&](auto& e) { return e.first == lane + "_Hit" || e.first == lane + "_UnHit"; }),
                    dof.v.end());
    {
        Strs d, s;
        for (auto& [k, c] : dof.v) {
            Strs dd, ss;
            for (auto& x : c) {
                if (is_dof(x)) {
                    string tok = x.substr(7, x.find_first_of(" \t", 7) - 7);
                    while (!tok.empty() && tok.back() == ',') tok.pop_back();
                    dd.push_back(tok);
                } else if (x != "On Error Resume Next") {
                    ss.push_back(sound_name(x));
                }
            }
            if (!dd.empty()) d.push_back(k + " (" + join(dd, ", ") + ")");
            if (!ss.empty()) s.push_back(k + " (" + join(ss, ", ") + ")");
        }
        if (!d.empty()) rep.push_back("DOF carried into the bridge: " + join(d, ", "));
        if (!s.empty()) rep.push_back("sounds carried into the bridge: " + join(s, ", "));
    }
    if (!m["b2s_name"].str.empty()) rename_game(lines, m["b2s_name"].str, rep);
    std::map<string, bool> had;
    const string drain = m["trough"]["drain"].str;
    for (const string& n : {string("Table1_Init"), string("Table1_KeyDown"), string("Table1_KeyUp"), string("Table1_Exit"),
                            string("Table1_Paused"), string("Table1_UnPaused"), drain + "_Hit"})
        had[n] = rename_sub(lines, n, rep);
    if (has_plunger)
        for (const char* ev : {"_Hit", "_UnHit"}) had[lane + ev] = rename_sub(lines, lane + ev, rep);
    for (auto& [name, s] : entries(m["switches"]))
        for (const char* ev : event_subs(event_of(*s))) had[name + ev] = rename_sub(lines, name + ev, rep);
    // `replaced_subs`: table subs a sub of extra_vbs takes the place of (Rush's hole that hands the
    // ball on instead of destroying it): the table's own is renamed <name>_orig, out of the way
    for (auto& n : m["replaced_subs"].arr) rename_sub(lines, n.str, rep);
    for (auto& [k, s] : entries(m["saucers"])) {
        rename_sub(lines, k + "_Hit", rep);
        for (auto& [f, fs] : entries((*s)["feeders"])) rename_sub(lines, f + "_Hit", rep);
    }
    for (const char* sub : {"SolLFlipper", "SolRFlipper", "SolULFlipper", "SolURFlipper"}) had[sub] = has_sub(lines, sub);
    {  // the table's callable, no-argument WireRampOff (vpxshadow.py's ramp_roll_off, PAD-1622)
        static const std::regex pat(R"(^\s*(?:Public\s+)?Sub\s+WireRampOff\s*(?:\(\s*\))?\s*(?::|'|$))", RI);
        had["WireRampOff"] = std::any_of(lines.begin(), lines.end(), [](const string& ln) { return std::regex_search(ln, pat); });
        if (had["WireRampOff"] && !entries(m["saucers"]).empty())
            rep.push_back("ramp sounds: each kicker takes the ball it holds off the table's "
                          "ramp-roll list first (WireRampOff), so no held ball stays on it");
    }
    {
        const auto flips = flipper_subs(m, had);
        if (flips.empty())
            rep.push_back("WARNING: the machine's flipper coils move nothing: the table has no SolLFlipper/SolRFlipper and the map "
                          "names no `flippers`");
        const Strs extra = split_lines(m["extra_vbs"].str);
        std::set<string> said;
        for (auto& [c, sub] : flips)
            if (said.insert(sub).second && !has_sub(lines, sub) && !has_sub(extra, sub))
                rep.push_back("WARNING: the map's flipper sub " + sub + " is in neither the table's script nor extra_vbs");
        // PAD-1511: the machine's upper flipper coil (34 sURFlipper / 36 sULFlipper) calls only a
        // sub the map names for it, unless the lower flipper's sub moves the upper bat too
        if (!flips.empty()) {
            Strs both = lines;
            both.insert(both.end(), extra.begin(), extra.end());
            auto flip = [&](const string& c) {
                for (auto& [k, v] : flips)
                    if (k == c) return v;
                return string();
            };
            for (auto [num, cnst, low] : {std::tuple{"34", "sURFlipper", "sLRFlipper"}, std::tuple{"36", "sULFlipper", "sLLFlipper"}}) {
                const json::Value* sol = m["solenoids"].get(num);
                if (!sol || !flip(cnst).empty()) continue;
                std::set<string> seen;
                if (bats_moved(both, flip(low), seen).size() < 2)
                    rep.push_back(string("WARNING: the machine's ") + (sol->get("name") ? (*sol)["name"].str : string(num)) + " coil (" + num +
                                  ") moves nothing: the map's `flippers` names no sub for " + cnst);
            }
        }
    }
    const NfzArm nfz = nfozzy_arming(m, had, lines, rep);
    std::vector<std::pair<string, string>> quiet;
    for (auto& n : m["quiet_subs"].arr) {
        string args;
        if (quiet_sub(lines, n.str, args, rep)) quiet.push_back({n.str, args});
    }
    const Strs walks = empty_walks(lines, quiet, rep);
    if (!walks.empty()) {
        lines.push_back("' UnSpike: what only a quieted Sub filled, empty, so its loops walk nothing (vpxshadow.py)");
        for (auto& v : walks) lines.push_back(v + " = Array()");
    }
    neuter(lines, m["neuter"], rep);
    route_b2s(lines, rep);
    had["PadLoadEM"] = early_b2s(lines, rep);
    own_lamp_reads(lines, rep);
    // PAD-1767: the map's `full_colour` overrules the guess - John Wick's SetLightColor dims Color,
    // but its arrows are white art, and a lit colour came out a pale pink
    const bool fc_map = m.get("full_colour") != nullptr;
    had["PadFullColour"] = fc_map ? truthy(m.get("full_colour"), false) : full_colour_lights(original);
    if (had["PadFullColour"])
        rep.push_back(string("lit RGB inserts take their colour whole (") +
                      (fc_map ? "the map's full_colour" : "the script's SetLightColor sets Color = ColorFull") + ")");
    string stub = m.get("pup_stub") && truthy(m.get("pup_stub"), false) ? pup_stub(lines, rep, m["pup_stub"].str == "always") : "";
    // PAD-1187: on by default: a FlexDMD (or UltraDMD) a PC has installed opens its own DMD window
    // over the machine's LCD. A map sets the key to false to keep the table's own library
    if (truthy(m.get("flexdmd_stub"), true)) stub += flexdmd_stub(lines, rep, "FlexDMD.FlexDMD", "PadNoFlex", "FlexDMD");
    if (truthy(m.get("ultradmd_stub"), true)) stub += flexdmd_stub(lines, rep, "UltraDMD.DMDObject", "PadNoUltra", "UltraDMD");
    flex_optional(lines, rep);
    // what core.vbs's PinMAMETimer expects a VPM table to declare, at the top (after Option Explicit)
    size_t at = 0;
    for (size_t i = 0; i < lines.size(); i++)
        if (istarts(lower(strip(lines[i])), 0, "option explicit")) { at = i + 1; break; }
    lines.insert(lines.begin() + long(at), "Const UseSolenoids = 1, UseLamps = 0, UseGI = 0, UsePdbLeds = 0   ' UnSpike: for core.vbs (vpxshadow.py)");
    {
        static const std::regex core_re(R"x(GetTextFile\("core\.vbs"\))x", RI);
        bool core = false;
        for (auto& l : lines)
            if (lower(l).find("core.vbs") != string::npos && std::regex_search(l, core_re)) { core = true; break; }
        if (!core) {  // a tribute on controller.vbs alone: the bridge's cvpmBallStack and vpmTimer need core.vbs
            size_t init = lines.size();
            for (size_t i = 0; i < lines.size(); i++) {
                const size_t j = skip_ws(lines[i], 0);
                if (istarts(lines[i], j, "sub") && j + 3 < lines[i].size() && is_ws(lines[i][j + 3]) &&
                    word_at(lines[i], skip_ws(lines[i], j + 3), "table1_init")) { init = i; break; }
            }
            lines.insert(lines.begin() + long(init), "ExecuteGlobal GetTextFile(\"core.vbs\")   ' UnSpike: the bridge needs core.vbs (vpxshadow.py)");
        }
    }
    const auto nudges = nudge_keys(lines, rep);
    Bytes text = join(lines, "\n") + gen({m, had, nudges, quiet, dof, lightseqs, nfz, &names}) + stub;
    if (!unlit.empty()) rep.insert(rep.begin(), "left out light(s) this copy of the table does not have: " + join(unlit, ", "));
    out.script = mute_music(batch_table_script(text), rep);
    out.streams = mute_sounds(t, m, rep);
    if (!retrofit_items(t, m, out.items, err) || !auto_plunger_item(t, m, out.streams, err) || !item_fields(t, m, out.streams, out.report, err)) return false;
    if (has_plunger && truthy(plunger.get("auto_plunger"), false))
        rep.push_back(plunger["autoplunge"].str + " made a solenoid launcher: the machine's launch coil fires it at full strength");
    return true;
}

}  // namespace unspike::vpx
