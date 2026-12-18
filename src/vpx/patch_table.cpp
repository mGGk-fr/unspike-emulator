// patch_table.cpp - the one entry point the launcher and unspike-vpxtool use.
#include "patch_table.h"

#include <windows.h>

#include <algorithm>
#include <regex>
#include <set>
#include <sstream>

#include "maps.h"
#include "patch_godzilla.h"
#include "patch_rom.h"
#include "patch_shadow.h"
#include "revisions_ini.h"  // kRevisionsIni: compat/vpx/revisions.ini
#include "version.h"
#include "vpxmerge.h"

namespace unspike::vpx {
using ::vpx::BuiltinMap;
using ::vpx::kMaps;
namespace {

std::wstring widen(const std::string& s) {
    std::wstring w(s.size(), L'\0');
    w.resize(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), int(w.size()))));
    return w;
}
std::string narrow(const std::wstring& w) {
    std::string s(w.size() * 3, '\0');
    s.resize(size_t(WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), int(s.size()), nullptr, nullptr)));
    return s;
}
std::string trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r"), z = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, z - a + 1);
}
std::string lower(std::string s) {
    for (auto& c : s) c = char(tolower(uint8_t(c)));
    return s;
}
std::string describe_table(const json::Value& t) {
    std::string by = t["by"].str.empty() ? "" : t["by"].str + "'s ";
    return by + "\"" + t["name"].str + "\"" + (t["where"].str.empty() ? "" : " (" + t["where"].str + ")");
}
std::string describe(const json::Value& m) { return describe_table(m["table"]); }
// a table spike2-vpx prepared: its script loads PADSPIKE2.vbs (or names its controller)
bool pad_patched(const Bytes& script) {
    return script.find("PADSPIKE2.vbs") != std::string::npos || script.find("Spike2Vpx.Controller") != std::string::npos;
}
// a table UnSpike prepared: prepare_table stamps the prepared copy's script with it (the write below)
bool unspike_prepared(const Bytes& script) {
    return script.find("' UnSpike patch: ") != std::string::npos;
}
// the table's own release constant, when the map names one (padvpx.py matches_script_release)
bool release_matches(const Bytes& script, const json::Value& m) {
    const auto& rel = m["table"]["script_version"];
    if (rel.type != json::Value::Object) return true;
    std::string c;
    for (char ch : rel["constant"].str) c += isalnum(uint8_t(ch)) || ch == '_' ? std::string(1, ch) : std::string("\\") + ch;
    const std::regex re("^[ \\t]*(?:(?:public|private)[ \\t]+)?const[ \\t]+" + c +
                            "[ \\t]*=[ \\t]*\"([^\"\\r\\n]+)\"[ \\t]*(?:'[^\\r\\n]*)?\\r?$",
                        std::regex::icase | std::regex::ECMAScript);
    const std::string lc = lower(rel["constant"].str);
    std::vector<std::string> found;
    size_t i = 0;
    while (i <= script.size()) {
        size_t j = script.find('\n', i);
        if (j == std::string::npos) j = script.size();
        const std::string line = script.substr(i, j - i);
        std::smatch mo;
        if (lower(line).find(lc) != std::string::npos && std::regex_match(line, mo, re)) found.push_back(mo[1].str());
        i = j + 1;
    }
    if (found.size() != 1) return false;
    for (auto& v : rel["values"].arr)
        if (v.str == found[0]) return true;
    return false;
}

}  // namespace

MapRevision map_revision(const std::string& stem) {
    MapRevision r;
    std::istringstream in(std::string(reinterpret_cast<const char*>(kRevisionsIni), sizeof kRevisionsIni));
    std::string line, sec;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[') {
            sec = trim(line.substr(1, line.find(']') - 1));
            continue;
        }
        if (sec != stem) continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = lower(trim(line.substr(0, eq))), v = trim(line.substr(eq + 1));
        if (k == "rev") r.rev = std::max(1, atoi(v.c_str()));
        else if (k == "note") r.note = v;
    }
    return r;
}

namespace {
// Maps the launcher never offers and the patcher never uses. `listed: false` in the map: one kept
// for a table's other edition (TMNT LE beside its Pro) or for a private table (D&D LE). And the
// maps UnSpike switches off itself, whatever spike2-vpx's map says, so a new import of the maps
// keeps them off: the TMNT LE with Glider, whose LE card starts no game yet.
const char* const kSwitchedOff[] = {"turtles_le_glider"};
bool off(const BuiltinMap& b, const json::Value& m) {
    for (const char* s : kSwitchedOff)
        if (std::string(b.stem) == s) return true;
    return m.get("listed") && m["listed"].type == json::Value::Bool && !m["listed"].b;
}
}  // namespace

std::vector<std::string> supported_tables() {
    std::vector<std::string> out;
    for (auto& b : kMaps) {
        json::Value m;
        if (::vpx::map_json(b, m) && !off(b, m)) out.push_back(describe(m));
    }
    return out;
}

namespace {
TableInfo info(const BuiltinMap& b, const json::Value& m) {
    const auto& t = m["table"];
    const MapRevision r = map_revision(b.stem);
    TableInfo ti{b.stem, t["name"].str, t["by"].str, t["where"].str, t["url"].str, m["output"].str, describe(m), r.rev, r.note};
    if (m.get("builds_on")) {
        ti.builds_on = true;
        const auto& f = t["patched_from"];
        ti.from_describe = f.type == json::Value::Object ? describe_table(f) : "the table it is made on";
        ti.from_url = f["url"].str;
    }
    return ti;
}
bool in(const std::vector<std::string>& v, const char* s) {
    for (auto& x : v)
        if (x == s) return true;
    return false;
}
}  // namespace

std::vector<TableInfo> tables_for_game(const std::string& game) {
    std::vector<TableInfo> out;
    for (auto& b : kMaps) {
        json::Value m;
        if (!::vpx::map_json(b, m) || off(b, m)) continue;
        const std::string g = m.get("game") && !m["game"].str.empty() ? m["game"].str : std::string(b.title);
        if (g == game) out.push_back(info(b, m));
    }
    return out;
}

std::vector<TableInfo> tables_by_stem(const std::vector<std::string>& stems) {
    std::vector<TableInfo> out;
    for (auto& s : stems)
        for (auto& b : kMaps) {
            json::Value m;
            if (s == b.stem && ::vpx::map_json(b, m) && !off(b, m)) out.push_back(info(b, m));
        }
    return out;
}

std::vector<TableInfo> all_tables() {
    std::vector<TableInfo> out;
    for (auto& b : kMaps) {
        json::Value m;
        if (::vpx::map_json(b, m) && !off(b, m)) out.push_back(info(b, m));
    }
    return out;
}

namespace {
// <out_dir>\tables.ini, created UTF-16 so the profile functions keep any path's characters
std::wstring prepared_ini(const std::wstring& out_dir, bool create) {
    const std::wstring ini = out_dir + L"\\" + kPreparedIni;
    if (create && GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES)
        if (FILE* f = _wfopen(ini.c_str(), L"wb")) {
            static const unsigned char bom[] = {0xFF, 0xFE};
            fwrite(bom, 1, sizeof bom, f);
            fclose(f);
        }
    return ini;
}
std::wstring profile(const std::wstring& ini, const std::wstring& sec, const wchar_t* key) {
    wchar_t buf[2048] = {};
    GetPrivateProfileStringW(sec.c_str(), key, L"", buf, 2048, ini.c_str());
    return buf;
}
void record(const std::wstring& out_dir, const std::wstring& src, const Prepared& p, const std::wstring& base) {
    const std::wstring ini = prepared_ini(out_dir, true);
    const std::wstring sec = p.dst.substr(p.dst.find_last_of(L"\\/") + 1);
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t when[32];
    swprintf(when, 32, L"%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    auto put = [&](const wchar_t* k, const std::wstring& v) {
        WritePrivateProfileStringW(sec.c_str(), k, v.c_str(), ini.c_str());
    };
    put(L"stem", widen(p.stem));
    put(L"rev", std::to_wstring(p.rev));
    put(L"unspike", widen(UNSPIKE_VERSION));
    put(L"source", src);
    WritePrivateProfileStringW(sec.c_str(), L"base", base.empty() ? nullptr : base.c_str(), ini.c_str());
    put(L"source_mac", widen(p.src_mac));
    put(L"prepared", when);
}
}  // namespace

std::vector<PreparedRecord> read_prepared(const std::wstring& out_dir) {
    std::vector<PreparedRecord> out;
    const std::wstring ini = prepared_ini(out_dir, false);
    if (GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES) return out;
    std::wstring names(32768, L'\0');
    names.resize(GetPrivateProfileSectionNamesW(names.data(), DWORD(names.size()), ini.c_str()));
    for (size_t i = 0; i < names.size();) {
        const std::wstring sec = names.c_str() + i;
        i += sec.size() + 1;
        if (sec.empty()) break;
        PreparedRecord r;
        r.file = sec;
        r.source = profile(ini, sec, L"source");
        r.base = profile(ini, sec, L"base");
        r.stem = narrow(profile(ini, sec, L"stem"));
        r.rev = _wtoi(profile(ini, sec, L"rev").c_str());
        r.unspike = narrow(profile(ini, sec, L"unspike"));
        r.src_mac = narrow(profile(ini, sec, L"source_mac"));
        r.when = narrow(profile(ini, sec, L"prepared"));
        out.push_back(std::move(r));
    }
    return out;
}

namespace {
// a map's patcher on `t`
bool run_patcher(const BuiltinMap& b, const Table& t, const json::Value& m, Patched& p, std::string& err) {
    return b.shadow ? patch_shadow(t, m, p, err) : patch_rom(t, m, p, err);
}
// `t` as the patch `p` leaves it, in memory (vpxmerge.h's N)
TableImage image_of(const Table& t, const Patched& p) {
    TableImage im;
    im.items = t.items;
    im.sounds = t.sounds;
    im.script = p.script;
    for (auto& [name, data] : p.streams) {
        const size_t n = name.rfind("GameItem", 0) == 0 ? 8 : name.rfind("Sound", 0) == 0 ? 5 : 0;
        if (!n) continue;
        const size_t k = size_t(atoi(name.c_str() + n));
        auto& v = n == 8 ? im.items : im.sounds;
        if (k < v.size()) v[k] = data;
    }
    im.items.insert(im.items.end(), p.items.begin(), p.items.end());
    return im;
}
bool is_builds_on(const json::Value& m) { return m.get("builds_on") != nullptr; }
}  // namespace

bool author_table(const std::wstring& file, TableInfo& map) {
    Table t;
    std::string err;
    if (!t.load(file, err)) return false;
    const Bytes script = t.script();
    if (!pad_patched(script)) return false;
    const std::string made_for = script_title(unspike_flavour(script));
    for (auto& b : kMaps) {
        json::Value c;
        if (!::vpx::map_json(b, c) || off(b, c) || !is_builds_on(c) || !detect(script, c)) continue;
        // the title the author's patch was made for is one of the maps this table fits (padvpx.py's
        // patch_of_this): the TMNT LE, or the glider map itself
        bool fits = false;
        for (auto& b2 : kMaps) {
            json::Value c2;
            if (b2.stem == made_for && ::vpx::map_json(b2, c2)) fits = detect(script, c2);
        }
        if (!fits) continue;
        map = info(b, c);
        return true;
    }
    return false;
}

bool prepare_table(const std::wstring& src, const std::wstring& out_dir, Prepared& out, std::string& err,
                   const std::vector<std::string>& only, const Progress& progress, const std::wstring& base) {
    auto step = [&](int i, const char* what) {
        if (progress) progress(i, kPrepareSteps, what);
    };
    step(1, "Opening the table");
    Table t;
    if (!t.load(src, err)) return false;
    step(2, "Identifying the table");
    const Bytes script = t.script();
    if (pad_patched(script)) {
        TableInfo ti;
        err = author_table(src, ti)
                  ? "this is " + ti.describe + ", a table made on another: prepare it with the original download it is made on, " +
                        ti.from_describe + (ti.from_url.empty() ? "" : " (" + ti.from_url + ")")
                  : "this table is already patched for spike2-vpx (it loads PADSPIKE2.vbs): choose the original download";
        return false;
    }
    if (unspike_prepared(script)) {
        err = "this table is already prepared by UnSpike (its script starts with an ' UnSpike patch:' mark): "
              "choose the original download";
        return false;
    }
    const BuiltinMap* pick = nullptr;
    json::Value m;
    // several maps may know one table, a release each (JP's Deadpool 6.1.0, 7.0.0, 7.0.1):
    // the first whose release the script declares, as padvpx.py does
    std::string known;               // the table, when only its release is not one UnSpike patches
    std::vector<std::string> releases;
    for (auto& b : kMaps) {
        if (!only.empty() && !in(only, b.stem)) continue;
        json::Value c;
        if (!::vpx::map_json(b, c) || off(b, c)) continue;
        // a map made on its author's own table is tried with that table, and only then
        if (is_builds_on(c) != !base.empty()) continue;
        if (!detect(script, c)) continue;
        if (!release_matches(script, c)) {
            if (known.empty()) known = describe(c);
            for (auto& v : c["table"]["script_version"]["values"].arr)
                if (!in(releases, v.str.c_str())) releases.push_back(v.str);
            continue;
        }
        pick = &b;
        m = std::move(c);
        break;
    }
    if (!pick && !known.empty()) {
        err = "this is " + known + ", but not a release UnSpike's maps are for (";
        for (size_t i = 0; i < releases.size(); i++) err += (i ? ", " : "") + releases[i];
        err += ")";
        return false;
    }
    if (!pick && !base.empty()) {
        err = "this is not the original download the author's table is made on";
        return false;
    }
    if (!pick && !only.empty()) {
        std::string other;  // which table it is, if UnSpike knows it for another card
        for (auto& b : kMaps) {
            json::Value c;
            if (::vpx::map_json(b, c) && detect(script, c)) { other = describe(c); break; }
        }
        err = other.empty() ? "this is not a table for this game. The tables it can be:"
                            : "this is " + other + ", not a table for this game. The tables it can be:";
        for (auto& ti : tables_by_stem(only)) err += "\n  " + ti.describe;
        return false;
    }
    if (!pick) {
        err = "UnSpike has no map for this table. The tables it can prepare:";
        for (auto& s : supported_tables()) err += "\n  " + s;
        return false;
    }
    out.title = pick->title;
    out.stem = pick->stem;
    out.rev = map_revision(pick->stem).rev;
    out.dst = out_dir + L"\\" + widen(m["output"].str);
    if (_wcsicmp(src.c_str(), out.dst.c_str()) == 0 || (!base.empty() && _wcsicmp(base.c_str(), out.dst.c_str()) == 0)) {
        err = "that is the prepared table: choose the original";
        return false;
    }
    step(3, "Checking its signature");
    if (!t.verify()) {
        err = "the table does not verify against its own signature (MAC): it was changed outside "
              "Visual Pinball, or it is a file version this patcher does not know";
        return false;
    }
    // the author's own table (`builds_on`): read and checked now, merged after the patch
    Table e;
    if (!base.empty()) {
        if (!e.load(base, err)) return false;
        if (!pad_patched(e.script()) || !detect(e.script(), m)) {
            err = "the author's table is not " + describe(m) + ": choose that table, as downloaded";
            return false;
        }
        if (!e.verify()) {
            err = "the author's table does not verify against its own signature (MAC)";
            return false;
        }
    }
    out.src_mac = hex(t.mac);
    out.report.push_back("table: " + describe(m) + " -> " + pick->title + " (patch " + out.stem + " rev " +
                         std::to_string(out.rev) + ")");
    out.report.push_back("source verifies: MAC " + hex(t.mac) + ", file version " + std::to_string(t.version) + ", " +
                         std::to_string(t.items.size()) + " items, " + std::to_string(t.sounds.size()) + " sounds");
    step(4, "Patching the table");
    Patched p;
    if (!run_patcher(*pick, t, m, p, err)) return false;
    // which patch made this copy, for whoever reads its script (the launcher reads tables.ini)
    const std::string mark = "' UnSpike patch: " + out.stem + " rev " + std::to_string(out.rev) + " (UnSpike " +
                             UNSPIKE_VERSION + ")\r\n";
    auto with_mark = [&](Bytes s) {
        const size_t at = s.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;  // after a UTF-8 mark
        s.insert(at, mark);
        return s;
    };
    step(5, "Writing the prepared copy");
    Bytes mac, final_script;
    MergePlan plan;
    bool merged = false;
    if (!base.empty()) {
        // the base the author's changes are told from: UnSpike's patch of the original with the
        // map the author's table was patched with (padvpx.py's rebase), when it is one UnSpike has
        const std::string made_for = script_title(unspike_flavour(e.script()));
        Bytes base_script;
        std::map<std::string, Bytes> base_items;
        bool have_base = false;
        for (auto& b : kMaps) {
            json::Value c;
            if (b.stem != made_for || !::vpx::map_json(b, c) || !detect(script, c)) continue;
            Patched bp;
            std::string berr;
            if (!run_patcher(b, t, c, bp, berr)) break;
            const TableImage bi = image_of(t, bp);
            base_script = bi.script;
            std::set<std::string> seen;
            for (auto& d : bi.items) {
                std::string key = item_info(d).name;
                for (auto& ch : key) ch = char(tolower(uint8_t(ch)));
                const std::string name = key;
                for (int k = 2; seen.count(key); k++) key = name + "#" + std::to_string(k);
                seen.insert(key);
                base_items[key] = d;
            }
            have_base = true;
            out.report.push_back("the author's table was patched as " + made_for + ": the author's changes are kept on top of this patch");
        }
        if (!have_base) out.report.push_back("WARNING: the author's table names no title UnSpike patches (" + made_for + ")");
        plan = merge_plan(t, e, image_of(t, p), have_base ? &base_script : nullptr, have_base ? &base_items : nullptr);
        merged = !plan.edits.empty();
    }
    if (merged) {
        plan.script = with_mark(plan.script);
        final_script = plan.script;
        if (!write_merge(e, out.dst, plan, mac, err)) return false;
    } else {
        final_script = p.script = with_mark(p.script);
        if (!write_patched(t, out.dst, &p.script, p.items, p.streams, mac, err)) return false;
    }
    step(6, "Checking the copy");
    Table check;
    if (!check.load(out.dst, err)) return false;
    if (!check.verify()) {
        DeleteFileW(out.dst.c_str());
        err = "the patched table does not verify against its new signature";
        return false;
    }
    out.report.push_back("wrote the patched table: MAC " + hex(mac) + ", +" + std::to_string(p.items.size()) + " items, " +
                         std::to_string(p.streams.size()) + " sounds muted");
    for (auto& r : p.report) out.report.push_back(r);
    if (!base.empty())
        for (auto& r : plan.report) out.report.push_back(r);
    {   // Visual Pinball runs a script beside the table in place of the one in it: a hand-edited
        // copy of an older patch there keeps whatever this patch changed off the table (vpxshadow.py)
        const std::wstring side = out.dst.substr(0, out.dst.size() - 4) + L".vbs";
        if (GetFileAttributesW(side.c_str()) != INVALID_FILE_ATTRIBUTES)
            out.report.push_back("WARNING: " + narrow(side.substr(side.find_last_of(L"\\/") + 1)) +
                                 " is beside it: Visual Pinball runs that script, not this patch's");
    }
    record(out_dir, src, out, base);
    // the new script beside the table, to read (the table carries its own copy)
    step(7, "Writing its script");
    const std::wstring sp = out.dst.substr(0, out.dst.size() - 4) + L".script.vbs";
    if (FILE* f = _wfopen(sp.c_str(), L"wb")) {
        fwrite(final_script.data(), 1, final_script.size(), f);
        fclose(f);
    }
    return true;
}

}  // namespace unspike::vpx
