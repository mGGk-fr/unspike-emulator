// vpxmerge.cpp - see vpxmerge.h (a port of spike2-vpx's vpxmerge.py).
#include "vpxmerge.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <regex>
#include <set>
#include <unordered_map>

namespace unspike::vpx {
namespace {

std::string lower(std::string s) {
    for (auto& c : s) c = char(tolower(uint8_t(c)));
    return s;
}
std::string replace_all(std::string s, const std::string& a, const std::string& b) {
    for (size_t i = 0; (i = s.find(a, i)) != std::string::npos; i += b.size()) s.replace(i, a.size(), b);
    return s;
}

// a script's lines, each with its line end (Python's splitlines(True), on \n)
std::vector<std::string> lines_of(const Bytes& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = s.find('\n', i);
        j = j == std::string::npos ? s.size() : j + 1;
        out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}
// a line as the diff compares it: without its line end, so \r\n and \n lines are the same line
std::string body(const std::string& l) {
    size_t n = l.size();
    while (n && (l[n - 1] == '\n' || l[n - 1] == '\r')) n--;
    return l.substr(0, n);
}
Bytes norm(const Bytes& s) { return replace_all(s, "\r\n", "\n"); }

// ---- a line diff (Myers): the changes from a to b, as (a from, a to, b from, b to)
struct Op { size_t i1, i2, j1, j2; };
std::vector<Op> diff(const std::vector<std::string>& A, const std::vector<std::string>& B) {
    std::unordered_map<std::string, int> ids;
    auto id = [&](const std::string& l) { return ids.emplace(body(l), int(ids.size())).first->second; };
    std::vector<int> a, b;
    for (auto& l : A) a.push_back(id(l));
    for (auto& l : B) b.push_back(id(l));
    size_t pre = 0;
    while (pre < a.size() && pre < b.size() && a[pre] == b[pre]) pre++;
    size_t suf = 0;
    while (suf < a.size() - pre && suf < b.size() - pre && a[a.size() - 1 - suf] == b[b.size() - 1 - suf]) suf++;
    const int n = int(a.size() - pre - suf), m = int(b.size() - pre - suf);
    std::vector<Op> ops;
    if (n == 0 && m == 0) return ops;
    auto A_ = [&](int x) { return a[pre + size_t(x)]; };
    auto B_ = [&](int y) { return b[pre + size_t(y)]; };
    const int max = n + m, off = max + 1;
    std::vector<int> v(size_t(2 * max + 3), 0);
    std::vector<std::vector<int>> trace;   // v as each step d found it, k from -d-1 to d+1
    int dfound = -1;
    constexpr int kMaxD = 20000;            // beyond this, one change over the whole middle
    for (int d = 0; d <= max && d <= kMaxD && dfound < 0; d++) {
        trace.emplace_back(v.begin() + (off - d - 1), v.begin() + (off + d + 2));
        for (int k = -d; k <= d; k += 2) {
            int x = (k == -d || (k != d && v[size_t(off + k - 1)] < v[size_t(off + k + 1)])) ? v[size_t(off + k + 1)]
                                                                                           : v[size_t(off + k - 1)] + 1;
            int y = x - k;
            while (x < n && y < m && A_(x) == B_(y)) x++, y++;
            v[size_t(off + k)] = x;
            if (x >= n && y >= m) { dfound = d; break; }
        }
    }
    if (dfound < 0) return {{pre, pre + size_t(n), pre, pre + size_t(m)}};
    // back from the end: each step's snake is matched lines, the move before it one edit
    std::vector<std::pair<int, int>> matches;   // (x, y), last first
    int x = n, y = m;
    for (int d = dfound; d > 0; d--) {
        const std::vector<int>& tv = trace[size_t(d)];
        auto vp = [&](int kk) { return tv[size_t(kk + d + 1)]; };
        const int k = x - y;
        const int pk = (k == -d || (k != d && vp(k - 1) < vp(k + 1))) ? k + 1 : k - 1;
        const int px = vp(pk), py = px - pk;
        while (x > px && y > py) matches.push_back({--x, --y});
        x = px, y = py;
    }
    while (x > 0 && y > 0) matches.push_back({--x, --y});
    std::reverse(matches.begin(), matches.end());
    int pa = 0, pb = 0;
    for (auto [mx, my] : matches) {
        if (mx > pa || my > pb) ops.push_back({pre + size_t(pa), pre + size_t(mx), pre + size_t(pb), pre + size_t(my)});
        pa = mx + 1, pb = my + 1;
    }
    if (pa < n || pb < m) ops.push_back({pre + size_t(pa), pre + size_t(n), pre + size_t(pb), pre + size_t(m)});
    return ops;
}

struct Hunk { size_t s, e; std::vector<std::string> lines; int side; };   // side 0: ours, 1: theirs
std::vector<Hunk> hunks(const std::vector<std::string>& a, const std::vector<std::string>& b, int side) {
    std::vector<Hunk> out;
    for (auto& o : diff(a, b)) out.push_back({o.i1, o.i2, std::vector<std::string>(b.begin() + long(o.j1), b.begin() + long(o.j2)), side});
    return out;
}
// two changes to the same lines of the base (or inserted at one place)
bool touch(const Hunk& h, const Hunk& g) {
    const size_t s1 = h.s, e1 = h.e, s2 = g.s, e2 = g.e;
    return std::max(s1, s2) < std::min(e1, e2) || s1 == s2 || (s1 == e1 && s2 < s1 && s1 < e2) || (s2 == e2 && s1 < s2 && s2 < e1);
}

// the marker comments a patch writes into the script (vpxmerge.py's _pad_lines), UnSpike's own
// "' UnSpike patch: <stem> rev <n>" first line left out: prepare_table writes it, not the patcher
std::set<std::string> pad_lines(const Bytes& script) {
    std::set<std::string> out;
    for (auto& l : lines_of(script)) {
        std::string t = body(l);
        const size_t a = t.find_first_not_of(" \t");
        if (a == std::string::npos) continue;
        t = t.substr(a);
        while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
        if (t.rfind("' UnSpike", 0) == 0 && t.rfind("' UnSpike patch:", 0) != 0) out.insert(t);
    }
    return out;
}

std::set<std::string> words(const Bytes& script) {
    std::set<std::string> out;
    std::string w;
    for (char c : script) {
        const char l = char(tolower(uint8_t(c)));
        if ((l >= 'a' && l <= 'z') || l == '_' || (!w.empty() && l >= '0' && l <= '9')) w += l;
        else if (!w.empty()) { out.insert(w); w.clear(); }
    }
    if (!w.empty()) out.insert(w);
    return out;
}

// {lower name: (index, stream)}; a second object of the same name is keyed `name#2`
using Named = std::vector<std::pair<std::string, const Bytes*>>;   // in the table's order
Named named(const std::vector<Bytes>& items) {
    Named out;
    std::set<std::string> seen;
    for (auto& d : items) {
        const std::string name = lower(item_info(d).name);
        std::string key = name;
        for (int k = 2; seen.count(key); k++) key = name + "#" + std::to_string(k);
        seen.insert(key);
        out.push_back({key, &d});
    }
    return out;
}
const Bytes* find(const Named& n, const std::string& key) {
    for (auto& [k, d] : n)
        if (k == key) return d;
    return nullptr;
}

// an item's top-level records as {(tag, n-th of that tag): bytes}, a drag point with everything
// nested in it as one unit, in the item's order; false when the item does not read as records
using Units = std::vector<std::pair<std::pair<std::string, int>, Bytes>>;
bool units(const Bytes& data, Units& out) {
    out.clear();
    std::map<std::string, int> seen;
    int depth = 0;
    size_t i = 4;
    while (i + 8 <= data.size()) {
        uint32_t size;
        memcpy(&size, data.data() + i, 4);
        if (size < 4 || i + 4 + size > data.size()) return false;
        const std::string tag = data.substr(i + 4, 4);
        const Bytes rec = data.substr(i, 4 + size);
        i += 4 + size;
        if (depth == 0) {
            const int n = seen[tag]++;
            out.push_back({{tag, n}, rec});
        } else {
            out.back().second += rec;
        }
        if (tag == "DPNT") depth++;
        else if (tag == "ENDB") {
            if (depth == 0) return true;
            depth--;
        }
    }
    return false;   // no closing ENDB
}
const Bytes* unit(const Units& u, const std::pair<std::string, int>& k) {
    for (auto& [key, b] : u)
        if (key == k) return &b;
    return nullptr;
}

// E's object with the fields the patch changed (O -> N) set to N's (vpxmerge.py's merge_item).
// how: "theirs" (E's), "ours" (N's), "fields" (E's with N's fields), "replaced" (N's whole);
// `kept`: whether a field both changed keeps E's value
Bytes merge_item(const Bytes& o, const Bytes& e, const Bytes& n, std::string& how, bool& kept) {
    kept = false;
    if (o == n) { how = "theirs"; return e; }
    if (e == o || e == n) { how = "ours"; return n; }
    Units uo, ue, un;
    if (!units(o, uo) || !units(e, ue) || !units(n, un)) { how = "replaced"; return n; }
    std::set<std::pair<std::string, int>> ko, kn;
    for (auto& [k, b] : uo) ko.insert(k);
    for (auto& [k, b] : un) kn.insert(k);
    if (ko != kn) { how = "replaced"; return n; }
    std::set<std::pair<std::string, int>> changed, keep;
    for (auto& [k, b] : uo)
        if (*unit(un, k) != b) changed.insert(k);
    for (auto& k : changed)
        if (!unit(ue, k)) { how = "replaced"; return n; }
    for (auto& k : changed) {
        const Bytes& be = *unit(ue, k);
        if (be != *unit(uo, k) && be != *unit(un, k)) keep.insert(k);
    }
    Bytes out = e.substr(0, 4);
    for (auto& [k, rec] : ue) out += changed.count(k) && !keep.count(k) ? *unit(un, k) : rec;
    how = "fields";
    kept = !keep.empty();
    return out;
}

std::string sound_name(const Bytes& d) {
    if (d.size() < 4) return {};
    int32_t n;
    memcpy(&n, d.data(), 4);
    return n >= 0 && size_t(n) <= d.size() - 4 ? lower(d.substr(4, size_t(n))) : std::string();
}

std::string few(std::vector<std::string> names, size_t n = 6) {
    std::string s;
    for (size_t i = 0; i < names.size() && i < n; i++) {
        const std::string k = names[i].substr(0, names[i].find('#'));
        s += (i ? ", " : "") + k;
    }
    if (names.size() > n) s += " and " + std::to_string(names.size() - n) + " more";
    return s;
}

}  // namespace

Bytes unspike_flavour(const Bytes& pad, const Bytes* patch) {
    std::set<std::string> known;
    if (patch)
        for (auto& l : lines_of(*patch)) known.insert(body(l));
    std::vector<std::string> ls = lines_of(pad);
    for (auto& l : ls) {
        const std::string was = l;
        l = replace_all(l, "PADSPIKE2.vbs", "UnSpike.vbs");
        l = replace_all(l, "padvpx_keys.txt", "unspike_vpx_keys.txt");
        l = replace_all(l, "beside this table (tools\\spike2_emu\\vpx)", "beside this table (UnSpike's vpx folder)");
        bool marked = false;
        for (const char* mark : {"' PAD:", "'---- PAD:", "' ---- PAD:", "'PAD neutered:"}) {
            const std::string m = mark, u = replace_all(m, "PAD", "UnSpike");
            if (l.find(m) != std::string::npos) {
                l = replace_all(l, m, u);
                marked = true;
            }
        }
        // UnSpike's marks write the machine's name in capitals
        if (marked) l = replace_all(l, "Spike 2 ", "SPIKE 2 ");
        if (patch && l != was && (known.count(body(was)) || !known.count(body(l)))) l = was;
    }
    Bytes out;
    for (auto& l : ls) out += l;
    return out;
}

std::string script_title(const Bytes& script) {
    static const std::regex res[] = {std::regex(R"x(^\s*Controller\.GameName\s*=\s*"([^"]+)")x"),
                                     std::regex(R"x(^\s*Const\s+cGameName\s*=\s*"([^"]+)")x", std::regex::icase)};
    for (auto& re : res)
        for (auto& l : lines_of(script)) {
            std::smatch m;
            const std::string b = body(l);
            if (std::regex_search(b, m, re)) return m[1].str();
        }
    return {};
}

Bytes merge_text(const Bytes& base, const Bytes& theirs, const Bytes& ours, std::vector<int>& clashes) {
    clashes.clear();
    const auto a = lines_of(base);
    std::vector<Hunk> hs = hunks(a, lines_of(ours), 0);
    for (auto& h : hunks(a, lines_of(theirs), 1)) hs.push_back(h);
    std::stable_sort(hs.begin(), hs.end(), [](const Hunk& x, const Hunk& y) { return std::tie(x.s, x.e) < std::tie(y.s, y.e); });
    std::vector<std::vector<Hunk>> regions;
    for (auto& h : hs) {
        bool join = false;
        if (!regions.empty()) {
            size_t me = 0;
            for (auto& g : regions.back()) me = std::max(me, g.e);
            join = h.s < me || std::any_of(regions.back().begin(), regions.back().end(), [&](const Hunk& g) { return touch(h, g); });
        }
        if (join) regions.back().push_back(h);
        else regions.push_back({h});
    }
    Bytes out;
    size_t at = 0;
    for (auto& reg : regions) {
        size_t s = SIZE_MAX, e = 0;
        for (auto& h : reg) s = std::min(s, h.s), e = std::max(e, h.e);
        for (size_t i = at; i < s; i++) out += a[i];
        auto side = [&](int name) {
            std::vector<std::string> got;
            size_t i = s;
            for (auto& h : reg)
                if (h.side == name) {
                    for (size_t k = i; k < h.s; k++) got.push_back(a[k]);
                    got.insert(got.end(), h.lines.begin(), h.lines.end());
                    i = h.e;
                }
            for (size_t k = i; k < e; k++) got.push_back(a[k]);
            return got;
        };
        bool has_ours = false, has_theirs = false;
        for (auto& h : reg) (h.side == 0 ? has_ours : has_theirs) = true;
        std::vector<std::string> take;
        if (!has_ours) {
            take = side(1);
        } else {
            take = side(0);
            if (has_theirs) {
                const auto t = side(1);
                bool same = t.size() == take.size();
                for (size_t k = 0; same && k < t.size(); k++) same = body(t[k]) == body(take[k]);
                if (!same) clashes.push_back(int(s) + 1);
            }
        }
        for (auto& l : take) out += l;
        at = e;
    }
    for (size_t i = at; i < a.size(); i++) out += a[i];
    return out;
}

MergePlan merge_plan(const Table& O, const Table& E, const TableImage& N, const Bytes* base_script_in,
                     const std::map<std::string, Bytes>* base_items_in) {
    MergePlan p;
    const Named oi = named(O.items), ei = named(E.items), ni = named(N.items);
    const Bytes& script_n = N.script;
    const Bytes script_e = unspike_flavour(E.script(), base_script_in ? base_script_in : &script_n);
    const Bytes* base_script = base_script_in;
    const std::map<std::string, Bytes>* base_items = base_items_in;
    p.script = script_n;
    std::vector<int> clashes;
    int script_edits = 0;
    // PAD-1868: a table from an older patch than the base lacks the base's patch lines; merged
    // against it, those older lines would look like the author's and win over N's
    bool stale = false;
    if (base_script) {
        const auto pb = pad_lines(*base_script), pe = pad_lines(script_e);
        stale = std::any_of(pb.begin(), pb.end(), [&](const std::string& l) { return !pe.count(l); });
    }
    if (stale) base_script = nullptr, base_items = nullptr;
    bool pad_left = false;
    if (base_script && norm(*base_script) != norm(script_e)) {
        p.script = merge_text(*base_script, script_e, script_n, clashes);
        script_edits = int(hunks(lines_of(*base_script), lines_of(script_e), 1).size());
        // what only spike2-vpx's runtime has must not stay: the table would load nothing
        for (const char* pad : {"PADSPIKE2.vbs", "Spike2Vpx.Controller", "PAD_NATIVE_SESSION", "padvpx_keys.txt"})
            if (p.script.find(pad) != std::string::npos) pad_left = true;
        if (pad_left) p.script = script_n, clashes.clear();
    }
    const auto words_n = words(script_n), words_e = words(script_e);
    std::vector<std::string> added, changed, removed, back, dropped, replaced, ours_kept;
    for (auto& [key, e] : ei) {
        const Bytes* n = find(ni, key);
        const Bytes* o = find(oi, key);
        if (base_items && !base_items->empty() && n) {
            auto it = base_items->find(key);
            if (it != base_items->end() && it->second == *e) {   // the patch's own, untouched: the new one
                p.items.push_back(*n);
                continue;
            }
        }
        if (n && o) {
            if (*e != *o && *o == *n) changed.push_back(key);
            std::string how;
            bool kept = false;
            p.items.push_back(merge_item(*o, *e, *n, how, kept));
            if (how == "replaced") replaced.push_back(key);
            else if (kept) ours_kept.push_back(key);
        } else if (n) {                     // the patch's own object, from an older patch
            p.items.push_back(*n);
        } else if (!o && (base_items ? base_items->count(key) > 0 : key.rfind("pad", 0) == 0)) {
            dropped.push_back(key);         // an older patch's own; this one has none
        } else {                            // the author's alone: added (or renamed)
            if (!o) added.push_back(key);
            else if (*o != *e) changed.push_back(key);
            p.items.push_back(*e);
        }
    }
    for (auto& [key, n] : ni) {
        if (find(ei, key)) continue;
        const std::string w = key.substr(0, key.find('#'));
        if (!find(oi, key)) p.items.push_back(*n);   // new from this patch
        else if (words_n.count(w) && !words_e.count(w)) { back.push_back(key); p.items.push_back(*n); }
        else removed.push_back(key);
    }
    // sounds the patch quietened, matched by name
    std::map<std::string, int> e_at;
    for (size_t i = 0; i < E.sounds.size(); i++) e_at.emplace(sound_name(E.sounds[i]), int(i));
    for (size_t i = 0; i < O.sounds.size() && i < N.sounds.size(); i++) {
        const Bytes &so = O.sounds[i], &sn = N.sounds[i];
        auto at = e_at.find(sound_name(sn));
        if (so != sn && at != e_at.end() && E.sounds[size_t(at->second)] != sn) p.sounds[at->second] = sn;
    }
    // the rest of the table: its settings and collections (images are not read here)
    std::vector<std::string> other;
    auto settings = [](const Table& t) {
        std::vector<std::pair<std::string, Bytes>> out;
        static const std::set<std::string> skip = {"CODE", "SEDT", "SSND", "SIMG", "SFNT", "SCOL"};
        for (auto& r : biff_records(t.gamedata))
            if (!skip.count(r.tag)) out.push_back({r.tag, r.payload});
        return out;
    };
    if (settings(E) != settings(O)) other.push_back("table settings");
    if (E.collections != O.collections) other.push_back("collections");
    if (!added.empty()) p.edits.push_back(std::to_string(added.size()) + " object(s) added: " + few(added));
    if (!changed.empty()) p.edits.push_back(std::to_string(changed.size()) + " object(s) changed: " + few(changed));
    if (!removed.empty()) p.edits.push_back(std::to_string(removed.size()) + " object(s) taken out: " + few(removed));
    if (script_edits) p.edits.push_back(std::to_string(script_edits) + " change(s) to the script");
    if (!other.empty()) {
        std::string s = "also kept: the author's ";
        for (size_t i = 0; i < other.size(); i++) s += (i ? ", " : "") + other[i];
        p.edits.push_back(s);
    }
    // the report (vpxmerge.py's report)
    if (p.edits.empty()) {
        p.report.push_back("the author's table has no changes of its own: it is the patch");
        return p;
    }
    p.report.push_back("kept the author's own changes to the table:");
    for (auto& e : p.edits) p.report.push_back("  " + e);
    if (!replaced.empty()) p.report.push_back("  UnSpike's fix replaced the author's version of " + few(replaced));
    if (!ours_kept.empty()) p.report.push_back("  kept the author's settings on " + few(ours_kept) + " where the patch sets them too");
    if (!clashes.empty()) {
        std::vector<std::string> at;
        for (int c : clashes) at.push_back(std::to_string(c));
        p.report.push_back("  " + std::to_string(clashes.size()) +
                           " of the author's script changes were on lines the patch changes, so the patch's lines were kept "
                           "there (near line " + few(at, 4) + ")");
    }
    if (pad_left)
        p.report.push_back("  WARNING: the author's own script changes were not kept: merged, they left spike2-vpx's own "
                           "lines in the table");
    else if (stale && norm(script_e) != norm(script_n))
        p.report.push_back("  WARNING: the author's own script changes were not kept: the table came from an older patch "
                           "than UnSpike's");
    else if (!base_script && norm(script_e) != norm(script_n))
        p.report.push_back("  WARNING: the author's own script changes were not kept: UnSpike could not tell them from the patch's");
    if (!back.empty())
        p.report.push_back("  put back " + few(back) + ": the new script uses " + (back.size() == 1 ? "it" : "them"));
    if (!dropped.empty())
        p.report.push_back("  took out " + few(dropped) + ": an older patch added " + (dropped.size() == 1 ? "it" : "them") +
                           ", and this one no longer does");
    return p;
}

bool write_merge(const Table& e, const std::wstring& dst, const MergePlan& p, Bytes& mac, std::string& err) {
    const Bytes gd = with_item_count(with_script(e.gamedata, p.script), int32_t(p.items.size()));
    if (gd.empty()) { err = "the author's table has no CODE or SEDT record"; return false; }
    std::map<std::string, Bytes> streams;
    for (size_t i = 0; i < p.items.size(); i++) streams["GameItem" + std::to_string(i)] = p.items[i];
    for (auto& [i, d] : p.sounds) streams["Sound" + std::to_string(i)] = d;
    std::vector<std::string> drop;   // fewer objects than E's when an older patch's own were taken out
    for (size_t i = p.items.size(); i < e.items.size(); i++) drop.push_back("GameItem" + std::to_string(i));
    return write_table(e, dst, gd, streams, drop, mac, err);
}

}  // namespace unspike::vpx
