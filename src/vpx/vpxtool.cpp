// vpxtool.cpp - unspike-vpxtool: UnSpike's Visual Pinball table patcher from a
// console, for development (the launcher has the same patcher behind a button).
//
//   unspike-vpxtool verify <table.vpx>          the table's MAC against the digest UnSpike computes
//   unspike-vpxtool script <table.vpx> [out]    the table's script
//   unspike-vpxtool items  <table.vpx>          its playfield objects
//   unspike-vpxtool patch  <table.vpx> <out dir> [author's table.vpx]
//                                       the patch of the built-in map that fits it (compat/vpx/); with the
//                                       author's own table, a map that builds_on it (vpxmerge.h)
//   unspike-vpxtool merge  <original.vpx> <author's.vpx> <patched.vpx> <out.vpx> [base.vbs]
//                                       vpxmerge.py's command line: the author's changes kept on the patch
//   unspike-vpxtool glider <map.json>   the glider script the TMNT patcher writes for a map (tests)
//   unspike-vpxtool dump   <table.vpx> <dir>      its script and every GameItem stream, raw (for tests)
//   unspike-vpxtool apply  <table.vpx> <map> <dir> [script]
//                                       one built-in map's patcher run as it is, no detection
//                                       (a test against spike2-vpx's Python patchers; with
//                                       [script], that text stands in for the table's)
#include <windows.h>

#include <cstdio>
#include <string>

#include "maps.h"
#include "patch_rom.h"
#include "patch_shadow.h"
#include "patch_table.h"
#include "vpxfile.h"
#include "vpxmerge.h"

using namespace unspike;
namespace json = unspike::json;

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: unspike-vpxtool verify|script|items|patch <table.vpx> [out]\n");
        return 2;
    }
    const std::wstring cmd = argv[1], path = argv[2];
    std::string err;
    if (cmd == L"patch") {
        if (argc < 4) return 2;
        unspike::vpx::Prepared p;
        const bool ok = unspike::vpx::prepare_table(path, argv[3], p, err, {}, {}, argc > 4 ? argv[4] : L"");
        if (ok) printf("wrote %ls (%s)\n", p.dst.c_str(), p.title.c_str());
        for (auto& r : p.report) printf("  %s\n", r.c_str());
        if (!ok) fprintf(stderr, "refused: %s\n", err.c_str());
        return ok ? 0 : 1;
    }
    auto slurp = [](const wchar_t* p, std::string& out) {
        FILE* f = _wfopen(p, L"rb");
        if (!f) return false;
        char buf[65536];
        for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) out.append(buf, n);
        fclose(f);
        return true;
    };
    if (cmd == L"glider") {
        std::string text;
        json::Value m;
        if (!slurp(argv[2], text) || !json::parse(text.data(), text.size(), m)) return 2;
        for (auto& l : unspike::vpx::turtles_glider_subs(m["glider"])) printf("%s\n", l.c_str());
        return 0;
    }
    if (cmd == L"merge" && argc > 5) {
        unspike::vpx::Table o, e, n;
        if (!o.load(argv[2], err) || !e.load(argv[3], err) || !n.load(argv[4], err)) {
            fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        std::string base;
        const bool has_base = argc > 6 && slurp(argv[6], base);
        const unspike::vpx::TableImage ni{n.items, n.sounds, n.script()};
        const auto plan = unspike::vpx::merge_plan(o, e, ni, has_base ? &base : nullptr, nullptr);
        for (auto& r : plan.report) printf("%s\n", r.c_str());
        unspike::vpx::Bytes mac;
        if (!unspike::vpx::write_merge(e, argv[5], plan, mac, err)) {
            fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        unspike::vpx::Table check;
        const bool ok = check.load(argv[5], err) && check.verify();
        printf("wrote %ls  verify %s  %zu objects\n", argv[5], ok ? "OK" : "MISMATCH", plan.items.size());
        return ok ? 0 : 1;
    }
    unspike::vpx::Table t;
    if (!t.load(path, err)) {
        fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    auto save = [](const std::wstring& p, const unspike::vpx::Bytes& b) {
        if (FILE* f = _wfopen(p.c_str(), L"wb")) {
            fwrite(b.data(), 1, b.size(), f);
            fclose(f);
        }
    };
    if (cmd == L"dump" && argc > 3) {
        const std::wstring dir = argv[3];
        CreateDirectoryW(dir.c_str(), nullptr);
        save(dir + L"\\script.vbs", t.script());
        for (size_t k = 0; k < t.items.size(); k++) save(dir + L"\\GameItem" + std::to_wstring(k) + L".bin", t.items[k]);
        printf("%zu items\n", t.items.size());
        return 0;
    }
    if (cmd == L"with-item" && argc > 5) {  // with-item <table> <n> <item file> <out.vpx>: a copy with GameItem<n> replaced
        FILE* f = _wfopen(argv[4], L"rb");
        if (!f) return 1;
        unspike::vpx::Bytes data;
        char buf[65536];
        for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) data.append(buf, n);
        fclose(f);
        unspike::vpx::Bytes mac;
        const bool ok = unspike::vpx::write_patched(t, argv[5], nullptr, {}, {{"GameItem" + std::to_string(_wtoi(argv[3])), data}}, mac, err);
        if (!ok) fprintf(stderr, "%s\n", err.c_str());
        return ok ? 0 : 1;
    }
    if (cmd == L"apply" && argc > 4) {
        char title[1024];
        WideCharToMultiByte(CP_UTF8, 0, argv[3], -1, title, sizeof title, nullptr, nullptr);
        const std::wstring dir = argv[4];
        CreateDirectoryW(dir.c_str(), nullptr);
        if (argc > 5) {
            FILE* f = _wfopen(argv[5], L"rb");
            if (!f) return 1;
            unspike::vpx::Bytes text;
            char buf[65536];
            for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
            fclose(f);
            t.gamedata = unspike::vpx::with_script(t.gamedata, text);
        }
        // a built-in map's title, or a map file (its base_map already merged): *.shadow.json is a tribute's
        const ::vpx::BuiltinMap* b = ::vpx::find_map(title);
        json::Value m;
        const std::string ts = title;
        bool shadow = b && b->shadow;
        if (ts.size() > 5 && ts.substr(ts.size() - 5) == ".json") {
            FILE* f = _wfopen(argv[3], L"rb");
            std::string text;
            char buf[65536];
            for (size_t n; f && (n = fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
            if (f) fclose(f);
            if (!json::parse(text.data(), text.size(), m)) {
                fprintf(stderr, "cannot read the map %s\n", title);
                return 2;
            }
            shadow = ts.find(".shadow.json") != std::string::npos;
        } else if (!b || !::vpx::map_json(*b, m)) {
            fprintf(stderr, "no built-in map %s\n", title);
            return 2;
        }
        unspike::vpx::Patched p;
        const bool ok = shadow ? unspike::vpx::patch_shadow(t, m, p, err) : unspike::vpx::patch_rom(t, m, p, err);
        std::string rep;
        for (auto& r : p.report) rep += r + "\n";
        if (!ok) rep += "ERROR: " + err + "\n";
        save(dir + L"\\report.txt", rep);
        if (!ok) {
            fprintf(stderr, "refused: %s\n", err.c_str());
            return 1;
        }
        save(dir + L"\\script.vbs", p.script);
        for (size_t k = 0; k < p.items.size(); k++) save(dir + L"\\item" + std::to_wstring(k) + L".bin", p.items[k]);
        for (auto& [name, data] : p.streams)
            if (name.rfind("GameItem", 0) == 0) save(dir + L"\\" + std::wstring(name.begin(), name.end()) + L".bin", data);
        printf("ok: %zu items, %zu streams\n", p.items.size(), p.streams.size());
        return 0;
    }
    if (cmd == L"verify") {
        const unspike::vpx::Bytes d = t.digest();
        printf("version %d  file MAC %s  computed %s  -> %s\n", t.version, t.mac.empty() ? "-" : unspike::vpx::hex(t.mac).c_str(),
               unspike::vpx::hex(d).c_str(), d == t.mac ? "OK" : "MISMATCH");
        return d == t.mac ? 0 : 1;
    }
    if (cmd == L"script") {
        const unspike::vpx::Bytes s = t.script();
        FILE* f = argc > 3 ? _wfopen(argv[3], L"wb") : stdout;
        if (!f) return 1;
        fwrite(s.data(), 1, s.size(), f);
        if (f != stdout) { fclose(f); printf("%zu bytes\n", s.size()); }
        return 0;
    }
    if (cmd == L"items") {
        printf("%zu items (SEDT says %d), %zu sounds\n", t.items.size(), t.item_count(), t.sounds.size());
        for (size_t k = 0; k < t.items.size(); k++) {
            const unspike::vpx::ItemInfo ii = unspike::vpx::item_info(t.items[k]);
            printf("%4zu %-10s %-24s", k, ii.kind.c_str(), ii.name.c_str());
            if (ii.has_pos) printf(" @(%.0f,%.0f)", ii.x, ii.y);
            printf("\n");
        }
        return 0;
    }
    return 2;
}
