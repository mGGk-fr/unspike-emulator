// patch_table.cpp - the one entry point the launcher and unspike-vpxtool use.
#include "patch_table.h"

#include <windows.h>

#include <regex>

#include "maps.h"
#include "patch_godzilla.h"
#include "patch_rom.h"
#include "patch_shadow.h"

namespace unspike::vpx {
using ::vpx::BuiltinMap;
using ::vpx::kMaps;
namespace {

std::wstring widen(const std::string& s) {
    std::wstring w(s.size(), L'\0');
    w.resize(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), int(w.size()))));
    return w;
}
std::string lower(std::string s) {
    for (auto& c : s) c = char(tolower(uint8_t(c)));
    return s;
}
std::string describe(const json::Value& m) {
    const auto& t = m["table"];
    std::string by = t["by"].str.empty() ? "" : t["by"].str + "'s ";
    return by + "\"" + t["name"].str + "\"" + (t["where"].str.empty() ? "" : " (" + t["where"].str + ")");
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

std::vector<std::string> supported_tables() {
    std::vector<std::string> out;
    for (auto& b : kMaps) {
        json::Value m;
        // `listed: false`: a map kept for a table's other edition (TMNT LE beside its Pro)
        if (::vpx::map_json(b, m) && !(m.get("listed") && m["listed"].type == json::Value::Bool && !m["listed"].b))
            out.push_back(describe(m));
    }
    return out;
}

namespace {
TableInfo info(const BuiltinMap& b, const json::Value& m) {
    const auto& t = m["table"];
    return {b.stem, t["name"].str, t["by"].str, t["where"].str, t["url"].str, m["output"].str, describe(m)};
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
        if (!::vpx::map_json(b, m)) continue;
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
            if (s == b.stem && ::vpx::map_json(b, m)) out.push_back(info(b, m));
        }
    return out;
}

bool prepare_table(const std::wstring& src, const std::wstring& out_dir, Prepared& out, std::string& err,
                   const std::vector<std::string>& only, const Progress& progress) {
    auto step = [&](int i, const char* what) {
        if (progress) progress(i, kPrepareSteps, what);
    };
    step(1, "Opening the table");
    Table t;
    if (!t.load(src, err)) return false;
    step(2, "Identifying the table");
    const Bytes script = t.script();
    const BuiltinMap* pick = nullptr;
    json::Value m;
    for (auto& b : kMaps) {
        if (!only.empty() && !in(only, b.stem)) continue;
        json::Value c;
        if (!::vpx::map_json(b, c)) continue;
        if (!detect(script, c)) continue;
        if (!release_matches(script, c)) {
            err = "this is " + describe(c) + ", but not the release UnSpike's map is for (" +
                  c["table"]["script_version"]["values"][0].str + ")";
            return false;
        }
        pick = &b;
        m = std::move(c);
        break;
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
    out.dst = out_dir + L"\\" + widen(m["output"].str);
    if (_wcsicmp(src.c_str(), out.dst.c_str()) == 0) {
        err = "that is the prepared table: choose the original";
        return false;
    }
    step(3, "Checking its signature");
    if (!t.verify()) {
        err = "the table does not verify against its own signature (MAC): it was changed outside "
              "Visual Pinball, or it is a file version this patcher does not know";
        return false;
    }
    out.report.push_back("table: " + describe(m) + " -> " + pick->title);
    out.report.push_back("source verifies: MAC " + hex(t.mac) + ", file version " + std::to_string(t.version) + ", " +
                         std::to_string(t.items.size()) + " items, " + std::to_string(t.sounds.size()) + " sounds");
    step(4, "Patching the table");
    Patched p;
    if (!(pick->shadow ? patch_shadow(t, m, p, err) : patch_rom(t, m, p, err))) return false;
    step(5, "Writing the prepared copy");
    Bytes mac;
    if (!write_patched(t, out.dst, &p.script, p.items, p.streams, mac, err)) return false;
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
    // the new script beside the table, to read (the table carries its own copy)
    step(7, "Writing its script");
    const std::wstring sp = out.dst.substr(0, out.dst.size() - 4) + L".script.vbs";
    if (FILE* f = _wfopen(sp.c_str(), L"wb")) {
        fwrite(p.script.data(), 1, p.script.size(), f);
        fclose(f);
    }
    return true;
}

}  // namespace unspike::vpx
