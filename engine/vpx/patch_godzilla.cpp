// patch_godzilla.cpp - a C++ port of spike2-vpx's patch_godzilla.py and
// vpxsounds.py (MIT, (c) D. Vanderburgh, A. J. Bergh), for UnSpike.
//
// WHAT CHANGES, all of it driven by compat/vpx/godzilla_le.vpxmap.json:
//
//   script   controller.vbs + SEGA.VBS -> UnSpike.vbs (UnSpike.Controller);
//            every switch number -> its SPIKE 2 id + 1000 (or dropped);
//            solenoid callbacks -> the SPIKE 2 coils; the trough grows to the
//            machine's six balls on TROUGH 1..6 + JAM; the right scoop becomes
//            a saucer the RIGHT SCOOP coil empties; Godzilla's magnet follows
//            the GODZILLA MAGNET coil, a new Mechagodzilla magnet the other;
//            UpdateLamps is regenerated: every table insert on its LED.
//   objects  one Light per insert the table had none for (cloned from L21)
//            and one Trigger for the Mechagodzilla magnet (cloned from
//            BottomMagnet); a Timer for scripted test keys.
//   sounds   the table's own music, voices and effects become 10 ms of
//            silence (the game plays the real ones); the playfield's
//            mechanical sounds stay. Sounds are not signed.
//
// Everything else - art, physics, ramps, the bridge - is marty02's.
//
// The script is handled as bytes, as stored: only ASCII is matched and
// rewritten, any other byte passes through untouched.
#include "patch_godzilla.h"

#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstring>
#include <regex>
#include <set>

namespace unspike::vpx {
namespace {

using std::string;
constexpr int LAMP_ARRAY = 3000;  // lamp numbers run to 1000 + 15 * 100 + 95
const auto RI = std::regex::icase | std::regex::ECMAScript;

string lower(string s) {
    for (auto& c : s) c = char(tolower(uint8_t(c)));
    return s;
}
bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }
string strip(const string& s) {
    size_t a = 0, b = s.size();
    while (a < b && is_ws(s[a])) a++;
    while (b > a && is_ws(s[b - 1])) b--;
    return s.substr(a, b - a);
}
string lstrip(const string& s) {
    size_t a = 0;
    while (a < s.size() && is_ws(s[a])) a++;
    return s.substr(a);
}
bool starts(const string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }
bool has(const string& s, const char* p) { return s.find(p) != string::npos; }
string replace_all(string s, const string& a, const string& b) {
    for (size_t i = 0; (i = s.find(a, i)) != string::npos; i += b.size()) s.replace(i, a.size(), b);
    return s;
}
bool search(const string& s, const std::regex& re, std::smatch* m = nullptr) {
    std::smatch tmp;
    return std::regex_search(s, m ? *m : tmp, re);
}
string fmt(const char* f, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, f);
    vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}
std::vector<string> split_lines(const string& s) {
    std::vector<string> out;
    size_t i = 0;
    for (;;) {
        const size_t j = s.find('\n', i);
        if (j == string::npos) { out.push_back(s.substr(i)); break; }
        out.push_back(s.substr(i, j - i));
        i = j + 1;
    }
    return out;
}
string join(const std::vector<string>& v, const string& sep) {
    string o;
    for (size_t k = 0; k < v.size(); k++) {
        if (k) o += sep;
        o += v[k];
    }
    return o;
}

int lamp_num(const json::Value& leds) { return 1000 + leds[0][0].i() * 100 + leds[0][1].i(); }

int sol_for_magnet(const json::Value& m, const char* magnet) {
    for (auto& [num, s] : m["solenoids"].obj)
        if (num != "_" && s["magnet"].str == magnet) return atoi(num.c_str());
    return 0;
}

std::vector<string> gen_sol_callbacks(const json::Value& m) {
    std::vector<string> out = {"'---- UnSpike: SPIKE 2 coils, numbered as godzilla_le.vpxmap.json `solenoids` says"};
    for (auto& [num, s] : m["solenoids"].obj) {
        if (num == "_" || s["callback"].type != json::Value::String || s["callback"].str.empty()) continue;
        const string& name = s["callback"].str;
        const char* alias = name == "SolRFlipper" ? "sLRFlipper" : name == "SolLFlipper" ? "sLLFlipper"
                          : name == "SolULFlipper" ? "sULFlipper" : nullptr;
        out.push_back(fmt("SolCallback(%s) = \"%s\"          ' %s", alias ? alias : num.c_str(), name.c_str(),
                          s["name"].str.c_str()));
    }
    return out;
}

std::vector<string> gen_update_lamps(const json::Value& m) {
    std::vector<string> out = {" '---- UnSpike: every insert on its SPIKE 2 LED (1000 + node * 100 + index)"};
    for (auto& [light, v] : m["lamps"].obj) {
        if (light == "_") continue;
        out.push_back(fmt(" NFadeL %d, %s    ' %s", lamp_num(v["leds"]), light.c_str(), v["name"].str.c_str()));
    }
    out.push_back(" '---- retrofit inserts the table had no light for");
    for (auto& [light, v] : m["retrofit_lights"]["lights"].obj)
        out.push_back(fmt(" NFadeL %d, %s", lamp_num(v["leds"]), light.c_str()));
    return out;
}

// The table script, rewired (patch_godzilla.py's patch_script).
string patch_script(const string& src, const json::Value& m, std::vector<string>& rep) {
    const string eol = src.find("\r\n") != string::npos ? "\r\n" : "\n";
    std::map<int, int> rewrite;
    for (auto& [k, v] : m["switch_rewrite"].obj)
        if (k != "_") rewrite[atoi(k.c_str())] = v.i();
    std::map<string, int> by_obj;
    for (auto& [k, v] : m["switch_by_object"].obj)
        if (k != "_") by_obj[k] = v.i();

    static const std::regex re_sub(R"(^(?:public |private )?sub\s+([A-Za-z0-9_]+))", RI);
    static const std::regex re_sw(R"((PulseSw\s*\(?\s*|Controller\.Switch\s*\(\s*)(\d+)(\s*\)?))", RI);
    static const std::regex re_pup(R"x(^set\s+puplayer\s*=\s*createobject\("pinupplayer\.pindisplay"\))x", RI);
    static const std::regex re_rom(R"x(cgamename\s*=\s*"([^"]*)")x", RI);
    static const std::regex re_exit(R"(^sub\s+table1?_exit\b)", RI);
    static const std::regex re_stop(R"(\bController\.Stop\b)", RI);
    static const std::regex re_solcb(R"(^solcallback\s*\()", RI);
    static const std::regex re_updl(R"(^sub\s+updatelamps\b)", RI);
    static const std::regex re_forx(R"(^for x = 0 to 200$)", RI);
    static const std::regex re_kick(R"(^kicker[123]\.(createball|kick))", RI);
    static const std::regex re_mag(R"(^m(top|middle|bottom|orbit)magnet\.solenoid\s*=)", RI);
    static const std::regex re_eqn(R"(=\s*\d+)");
    static const std::regex re_k9(R"(^sub\s+k9_hit)", RI);
    static const std::regex re_tmr(R"(^sub\s+timer0(09|10)_timer)", RI);

    std::vector<string> out;
    string cur_sub;  // "" = none
    int dropped = 0;
    bool in_update_lamps = false, in_sol_block = false;
    const bool has_saucer_lock = has(lower(src), "sub soundsaucerlock");
    const auto trough = m["switch_holds"]["trough"];
    // a table that nudges from its own key handler keeps its nudge; else PadNudgeKey (issue #10)
    static const std::regex re_nudge(R"(\bif\s+keycode\s*=\s*(left|right|center)tiltkey\b)", RI);
    static const std::regex re_keydown(R"(^sub\s+table1_keydown\b)", RI);
    bool own_nudge = false;
    for (const string& l : split_lines(src)) {
        const size_t q = l.find('\'');
        if (std::regex_search(q == string::npos ? l : l.substr(0, q), re_nudge)) own_nudge = true;
    }

    // every switch number in a line through `f`
    auto sw_sub = [&](const string& line, auto f) {
        string o;
        auto begin = std::sregex_iterator(line.begin(), line.end(), re_sw);
        size_t last = 0;
        for (auto it = begin; it != std::sregex_iterator(); ++it) {
            const auto& mm = *it;
            o += line.substr(last, size_t(mm.position(0)) - last);
            o += mm[1].str() + f(atoi(mm[2].str().c_str()), mm[0].str()) + mm[3].str();
            last = size_t(mm.position(0) + mm.length(0));
        }
        return o + line.substr(last);
    };

    for (const string& raw : split_lines(src)) {
        string line = raw;
        while (!line.empty() && line.back() == '\r') line.pop_back();
        const string s = strip(line), low = lower(s);
        const string cs = lower(cur_sub);
        const bool is_end = low == "end sub";

        // subs dropped or replaced whole (before the sub tracking, so their End Sub goes with them)
        if (cur_sub == "\x01drop") {
            if (is_end) cur_sub.clear();
            continue;
        }
        if (cur_sub == "\x01K9_Hit_replaced") {
            if (is_end) { out.push_back(line); cur_sub.clear(); }
            continue;
        }
        std::smatch mm;
        if (search(s, re_sub, &mm)) cur_sub = mm[1].str();
        if (is_end) {
            if (in_update_lamps) {
                for (auto& l : gen_update_lamps(m)) out.push_back(l);
                in_update_lamps = false;
            }
            cur_sub.clear();
        }
        const string csub = lower(cur_sub);

        // the header: our system script, our title
        if (starts(low, "executeglobal gettextfile(\"controller.vbs\")")) {
            out.push_back("ExecuteGlobal GetTextFile(\"UnSpike.vbs\")");
            continue;
        }
        if (starts(low, "if err then msgbox \"you need the controller.vbs")) {
            out.push_back("If Err Then MsgBox \"You need UnSpike.vbs beside this table (UnSpike's vpx folder)\"");
            continue;
        }
        if (search(low, re_pup)) {
            const string indent = line.substr(0, line.size() - lstrip(line).size());
            out.push_back(indent + "Set PuPlayer = Nothing : On Error Resume Next : " + s + " : On Error Goto 0");
            continue;
        }
        if (starts(low, "const cgamename=")) {
            out.push_back(fmt("Const cGameName=\"%s\",UseSolenoids=2,UseLamps=0,UseGI=0, SCoin=\"coin\"", m["title"].str.c_str()));
            if (search(low, re_rom, &mm)) out.push_back("PadB2SName = \"" + mm[1].str() + "\"");
            out.push_back("Dim mMechaMagnet, bsScoop");
            continue;
        }
        if (search(low, re_exit) && has(low, "controller.stop")) {
            out.push_back(std::regex_replace(line, re_stop, "Controller.Stop : PadStopB2S", std::regex_constants::format_first_only));
            continue;
        }
        if (starts(low, "loadvpm ")) {
            out.push_back("LoadVPM \"01000000\",\"UnSpike.vbs\",3.10");
            continue;
        }
        // the table hands its tilt keys to vpmKeyDown, which never nudged (issue #10)
        if (!own_nudge && search(low, re_keydown)) {
            out.push_back(line);
            out.push_back("\tPadNudgeKey KeyCode   ' UnSpike.vbs: the nudge keys");
            continue;
        }

        // solenoid callbacks: the Sega block goes, ours comes (once: the block has a blank line in it)
        if (search(low, re_solcb)) {
            if (!in_sol_block) {
                in_sol_block = true;
                for (auto& l : gen_sol_callbacks(m)) out.push_back(l);
            }
            continue;
        }

        // UpdateLamps is regenerated whole
        if (search(low, re_updl)) {
            out.push_back(line);
            in_update_lamps = true;
            continue;
        }
        if (in_update_lamps) continue;
        if (starts(low, "dim ") && has(low, "(200)") && (has(low, "lampstate") || has(low, "flash"))) {
            // LampState/FadingLevel and the Flash* arrays beside them: InitLamps walks them all to one bound
            out.push_back(replace_all(line, "(200)", fmt("(%d)", LAMP_ARRAY)));
            continue;
        }
        if (search(low, re_forx)) {
            out.push_back(replace_all(line, "200", std::to_string(LAMP_ARRAY)));
            continue;
        }

        // the trough: six balls on the machine's own switches
        if (starts(low, "bstrough.initsw")) {
            string l = "\t\tbsTrough.InitSw 0";
            for (auto& x : trough.arr) l += fmt(",1%03d", x.i());
            out.push_back(l);
            continue;
        }
        if (starts(low, "bstrough.balls")) {
            out.push_back("\t\tbsTrough.Balls = 6");
            continue;
        }
        if (search(low, re_kick)) continue;  // Sega's three captive balls

        // magnets: Sega's four never energise, Godzilla's follows its coil
        if (search(low, re_mag)) {
            out.push_back(std::regex_replace(line, re_eqn, "= 0"));
            continue;
        }
        if (starts(low, ".initmagnet magna2")) {
            out.push_back(line);
            out.push_back(fmt("\t.Solenoid = %d   ' GODZILLA MAGNET, node 9 coil 6", sol_for_magnet(m, "mMagnaSave2")));
            continue;
        }
        if (csub == "tr12_hit" && has(low, "magnet") && !starts(low, "playsound")) continue;  // the Sega game's magnet timer
        if (csub == "magnettimer002_timer" && has(low, "magneton")) continue;

        // the right scoop: a saucer the RIGHT SCOOP coil empties
        if (search(low, re_k9)) {
            out.push_back("Sub K9_Hit");
            out.push_back("\tbsScoop.AddBall Me        ' RIGHT SCOOP switch held until the coil kicks");
            out.push_back("\tPlaySound \"combo\"");
            cur_sub = "\x01K9_Hit_replaced";
            continue;
        }
        if (search(low, re_tmr)) {
            cur_sub = "\x01drop";
            continue;
        }

        // flippers: the upper left one on its own coil
        if (csub == "sollflipper" && has(low, "leftflipperh")) continue;
        if (csub == "solrelease" && has(low, "pulsesw")) continue;  // the trough switches say it

        // v3.1: K5_hit destroys ActiveBall before SoundSaucerLock reads it
        if (has_saucer_lock && csub == "k5_hit") {
            if (starts(low, "k5.destroyball")) {
                out.push_back("\tSoundSaucerLock");
                out.push_back(line);
                continue;
            }
            if (starts(low, "soundsaucerlock")) continue;
        }

        // switch numbers
        if (auto it = by_obj.find(cur_sub); it != by_obj.end()) {
            const string l2 = sw_sub(line, [&](int, const string&) { return std::to_string(1000 + it->second); });
            if (l2 != line) rep.push_back(fmt("%s: -> %d", cur_sub.c_str(), 1000 + it->second));
            line = l2;
        } else {
            line = sw_sub(line, [&](int n, const string&) {
                if (n >= 1000) return std::to_string(n);
                const auto f = rewrite.find(n);
                const int sid = f == rewrite.end() ? 0 : f->second;
                if (sid == 0) { dropped++; return string("0"); }
                return std::to_string(1000 + sid);
            });
        }
        out.push_back(line);

        // extra edges, inside the sub they belong to
        if (csub == "k5_hit" && starts(low, "k6.kick"))
            out.push_back("\tvpmTimer.AddTimer 1200, \"vpmTimer.PulseSw 1075 '\"   ' BUILDING EXIT opto");
        if (csub == "tflash_hit" && starts(low, "flashforms f7")) out.push_back("\tvpmTimer.PulseSw 1074   ' BIG LOOP EXIT");
        if (csub == "k2_hit" && starts(low, "k3.kick")) out.push_back("\tvpmTimer.PulseSw 1081   ' R RAMP MADE OPTO");

        // init additions
        string unq = low;
        while (!unq.empty() && unq[0] == '\'') unq.erase(0, 1);
        if (starts(lstrip(unq), "bstrough.initexitsnd")) {
            out.push_back("");
            out.push_back("\tSet bsScoop = New cvpmBallStack");
            out.push_back("\t\tbsScoop.InitSaucer K9, 1053, 165, 7     ' RIGHT SCOOP switch; the coil kicks it out");
            out.push_back("\t\tbsScoop.InitExitSnd SoundFX(\"kicker\",DOFContactors), SoundFX(\"Solenoid\",DOFContactors)");
            out.push_back("");
            out.push_back("\tSet mMechaMagnet = New cvpmMagnet");
            out.push_back("\t\tmMechaMagnet.InitMagnet MechaMagnet, 60");
            out.push_back(fmt("\t\tmMechaMagnet.Solenoid = %d            ' MECHAGODZILLA MAGNET, node 9 coil 7",
                              sol_for_magnet(m, "mMechaMagnet")));
            out.push_back("\t\tmMechaMagnet.GrabCenter = True");
            out.push_back("\t\tmMechaMagnet.CreateEvents \"mMechaMagnet\"");
        }
    }

    std::vector<string> tail = {
        "", "",
        "'---- UnSpike: scripted keys for a test run. Visual Pinball polls its keyboard",
        "'---- itself, so a test cannot hand it a key from outside; this timer reads",
        "'---- %TEMP%\\unspike_vpx_keys.txt (one `down <code>` / `up <code>` per line,",
        "'---- DirectInput codes: 2 = Start, 42 = left flipper, 54 = right, 28 = launch)",
        "'---- and feeds the table's own key handlers, then deletes the file.",
        "Sub PadTestTimer_Timer",
        "\tOn Error Resume Next",
        "\tDim fso, p, f, parts",
        "\tSet fso = CreateObject(\"Scripting.FileSystemObject\")",
        "\tp = fso.GetSpecialFolder(2) & \"\\unspike_vpx_keys.txt\"",
        "\tIf Not fso.FileExists(p) Then Exit Sub",
        "\tSet f = fso.OpenTextFile(p, 1)",
        "\tDo While Not f.AtEndOfStream",
        "\t\tparts = Split(Trim(f.ReadLine), \" \")",
        "\t\tIf UBound(parts) = 1 Then",
        "\t\t\tIf parts(0) = \"down\" Then Table1_KeyDown CInt(parts(1))",
        "\t\t\tIf parts(0) = \"up\" Then Table1_KeyUp CInt(parts(1))",
        "\t\tEnd If",
        "\tLoop",
        "\tf.Close",
        "\tfso.DeleteFile p",
        "End Sub",
        "",
        "'---- UnSpike: edges the Sega script never sent ----",
        "Sub Gate4_Hit : vpmTimer.PulseSw 1051 : End Sub          ' MECHA EXIT BOTTOM",
    };
    for (auto& [name, v] : m["retrofit_triggers"].obj)
        if (name != "_" && v["switch"].i())
            tail.push_back(fmt("Sub %s_Hit : vpmTimer.PulseSw %d : End Sub   ' %s", name.c_str(), 1000 + v["switch"].i(),
                               v["use"].str.c_str()));
    for (const char* l : {"Sub SolULFlipper(Enabled)", "\tIf Enabled Then",
                          "\t\tPlaySound SoundFX(\"fx_Flipperup\",DOFContactors):LeftFlipperH.RotateToEnd", "\tElse",
                          "\t\tPlaySound SoundFX(\"fx_Flipperdown\",DOFContactors):LeftFlipperH.RotateToStart",
                          "\tEnd If", "End Sub", ""})
        tail.push_back(l);
    rep.push_back(fmt("switch edges dropped (no SPIKE 2 switch): %d", dropped));
    return join(out, eol) + join(tail, eol);
}

// ---- the script's PlayMusic (Visual Pinball's Music folder) -> empty subs (vpxsounds.py)
size_t statement_end(const string& line, size_t start) {
    bool inq = false;
    for (size_t i = start; i < line.size(); i++) {
        const char ch = line[i];
        if (ch == '"') inq = !inq;
        else if (!inq && (ch == ':' || ch == '\'')) return i;
    }
    return line.size();
}

int argcount(string text) {
    static const std::regex re_else(R"(\s+Else\b)", RI);
    std::smatch m;
    if (std::regex_search(text, m, re_else)) text = text.substr(0, size_t(m.position(0)));
    text = strip(text);
    if (!text.empty() && text[0] == '(') {
        int depth = 0;
        bool inq = false;
        for (size_t i = 0; i < text.size(); i++) {
            const char ch = text[i];
            if (ch == '"') inq = !inq;
            else if (!inq && ch == '(') depth++;
            else if (!inq && ch == ')') {
                if (--depth == 0) {
                    if (strip(text.substr(i + 1)).empty()) text = text.substr(1, i - 1);
                    break;
                }
            }
        }
    }
    int depth = 0, n = 0;
    bool inq = false, seen = false;
    for (char ch : text) {
        if (ch == '"') inq = !inq;
        else if (!inq) {
            if (ch == '(') depth++;
            else if (ch == ')') depth--;
            else if (ch == ',' && depth == 0) n++;
        }
        if (!is_ws(ch)) seen = true;
    }
    return seen ? n + 1 : 0;
}

bool in_string(const string& line, size_t i) {
    size_t q = 0;
    for (size_t k = 0; k < i && k < line.size(); k++) q += line[k] == '"';
    return q % 2 == 1;
}

string quiet_music(const string& script, std::vector<string>& rep) {
    static const std::regex re_def(R"(^\s*(Public\s+|Private\s+)?Sub\s+PlayMusic\b)", RI);
    static const std::regex re_call(R"(\bPlayMusic\b)", RI);
    std::vector<string> lines = split_lines(script);
    for (auto& l : lines)
        if (search(l, re_def)) {
            rep.push_back("music: the script's own PlayMusic is left to it");
            return script;
        }
    std::set<int> used;
    for (auto& line : lines) {
        if (starts(strip(line), "'")) continue;
        string o;
        size_t pos = 0;
        bool any = false;
        for (auto it = std::sregex_iterator(line.begin(), line.end(), re_call); it != std::sregex_iterator(); ++it) {
            const size_t st = size_t(it->position(0)), en = st + size_t(it->length(0));
            if (st < pos || in_string(line, st)) continue;
            const size_t q = line.find('\'');
            if (q != string::npos && !in_string(line, q) && q < st) break;
            const int n = std::max(1, argcount(line.substr(en, statement_end(line, en) - en)));
            used.insert(n);
            o += line.substr(pos, st - pos) + "PadNoMusic" + std::to_string(n);
            pos = en;
            any = true;
        }
        if (any) line = o + line.substr(pos);
    }
    string text = join(lines, "\n");
    if (used.empty()) return text;
    rep.push_back("music: PlayMusic (the Music folder) goes nowhere");
    text += "\n'---- UnSpike: the machine plays the music; the table's own songs stay quiet";
    for (int n : used) {
        string args;
        for (int k = 0; k < n; k++) args += (k ? ", a" : "a") + std::to_string(k);
        text += fmt("\nSub PadNoMusic%d(%s) : End Sub", n, args.c_str());
    }
    return text + "\n";
}

// ---- the table's own sounds (vpxsounds.py)
// THE SOUND RECORD (GameStg/Sound<n>, pintable.cpp LoadSoundFromStream):
// [i32 len][name] [i32 len][path] [i32 len][lowercase name, older files only]
// then for a .wav path (or one with no extension) an 18-byte WAVEFORMATEX,
// then [i32 len][data], then 17 bytes: output (u8, 0 table / 1 backglass),
// volume, balance, fade and volume again.
constexpr size_t TRAILER = 17;
struct Sound { string name, path, lower; bool three = false, wav = false; Bytes trailer; };

bool is_wav(const string& path) {
    const size_t sl = path.find_last_of("/\\");
    string base = sl == string::npos ? path : path.substr(sl + 1);
    size_t a = 0;
    while (a < base.size() && base[a] == '.') a++;
    const size_t dot = base.find_last_of('.');
    if (dot == string::npos || dot < a) return true;
    return lower(base.substr(dot)) == ".wav";
}

bool read_sound(const Bytes& d, Sound& s) {
    for (int strings : {3, 2}) {
        size_t o = 0;
        std::vector<string> parts;
        bool bad = false;
        for (int k = 0; k < strings; k++) {
            int32_t n;
            if (o + 4 > d.size()) { bad = true; break; }
            memcpy(&n, d.data() + o, 4);
            if (n < 0 || o + 4 + size_t(n) > d.size()) { bad = true; break; }
            parts.push_back(d.substr(o + 4, size_t(n)));
            o += 4 + size_t(n);
        }
        if (bad) continue;
        const bool wav = is_wav(parts[1]);
        if (wav) o += std::min<size_t>(18, d.size() - o);
        int32_t n;
        if (o + 4 > d.size()) continue;
        memcpy(&n, d.data() + o, 4);
        if (n < 0 || o + 4 + size_t(n) + TRAILER != d.size()) continue;
        s.name = parts[0];
        s.path = parts[1];
        s.three = strings == 3;
        if (s.three) s.lower = parts[2];
        s.wav = wav;
        s.trailer = d.substr(o + 4 + size_t(n));
        return true;
    }
    return false;
}

bool mechanical(const string& name, int output) {
    static const char* const custom_pre[] = {"vo", "sfx", "mu", "music", "song", "say", "quote", "callout", "speech", "voice",
                                             "attract", "fanfare", "b66", "mk", "stern-svc", "scorbit"};
    static const char* const custom_words[] = {"shoot", "golden", "startball", "crash", "dino", "bomb", "bounty",
                                               "initials", "endofball", "barchetta", "drum"};
    static const char* const mech_names[] = {"bottomjet", "leftjet", "rightjet", "fx_lrturn", "fx_lrbump"};
    static const char* const mech[] = {
        "ball", "roll", "flip", "rubber", "metal", "wood", "plastic", "wire", "ramp", "drain", "trough", "plunge",
        "kick", "saucer", "scoop", "hole", "popper", "vuk", "eject", "sling", "bumper", "target", "drop", "dtreset",
        "gate", "spinner", "sensor", "trigger", "switch", "solenoid", "solon", "soloff", "coil", "relay", "motor",
        "diverter", "post", "magnet", "knock", "nudge", "coin", "button", "apron", "arch", "wall", "collide", "bounce",
        "pinhit", "peg", "release", "launch", "shake", "gion", "gioff", "flasher", "lockup", "subway", "enter",
        "playfield", "rollover", "bridge", "rotary"};
    if (output == 1) return false;  // the backglass: music and voices
    const string low = lower(name);
    for (const char* p : custom_pre) {
        const size_t n = strlen(p);
        if (low.compare(0, n, p) == 0 && (low.size() == n || !isalpha(uint8_t(low[n])))) return false;
    }
    for (const char* w : custom_words)
        if (has(low, w)) return false;
    for (const char* w : mech_names)
        if (low == w) return true;
    for (const char* w : mech)
        if (has(low, w)) return true;
    return false;
}

Bytes silent(const Sound& s) {
    auto lp = [](const string& b) {
        const int32_t n = int32_t(b.size());
        return Bytes(reinterpret_cast<const char*>(&n), 4) + b;
    };
    Bytes out = lp(s.name) + lp((s.path.empty() ? s.name : s.path) + ".unspike-muted.wav");
    if (s.three) out += lp(s.lower);
    const uint16_t f[] = {1, 1};
    const uint32_t rate[] = {44100, 88200};
    const uint16_t g[] = {2, 16, 0};
    out += Bytes(reinterpret_cast<const char*>(f), 4) + Bytes(reinterpret_cast<const char*>(rate), 8) +
           Bytes(reinterpret_cast<const char*>(g), 6);
    out += lp(Bytes(441 * 2, '\0'));  // 10 ms of 16-bit mono silence
    return out + s.trailer;
}

std::map<string, Bytes> quiet_sounds(const Table& t, const json::Value& m, std::vector<string>& rep) {
    std::set<string> mute;
    for (auto& v : m["mute_sounds"].arr) mute.insert(lower(v.str));
    std::map<string, Bytes> streams;
    int kept = 0, muted = 0;
    string odd;
    for (size_t k = 0; k < t.sounds.size(); k++) {
        Sound s;
        if (!read_sound(t.sounds[k], s)) {
            odd += (odd.empty() ? "Sound" : ", Sound") + std::to_string(k);
            continue;
        }
        if (mechanical(s.name, uint8_t(s.trailer[0])) && !mute.count(lower(s.name))) {
            kept++;
            continue;
        }
        streams["Sound" + std::to_string(k)] = silent(s);
        muted++;
    }
    rep.push_back(fmt("sounds: kept %d of the playfield's, muted %d of the table's own music, voices and effects", kept, muted));
    if (!odd.empty()) rep.push_back("WARNING: sound record(s) of an unknown layout left as they are: " + odd);
    return streams;
}

// ---- new objects: retrofit lights, the magnet trigger, the test-key timer
bool retrofit_items(const Table& t, const json::Value& m, std::vector<Bytes>& items, string& err) {
    std::map<string, std::pair<string, const Bytes*>> by_name;
    for (auto& d : t.items) {
        const ItemInfo ii = item_info(d);
        by_name[ii.name] = {ii.kind, &d};
    }
    auto source = [&](const string& name, const char* kind) -> const Bytes* {
        auto it = by_name.find(name);
        if (it == by_name.end() || it->second.first != kind) {
            err = "the table has no " + string(kind) + " named " + name;
            return nullptr;
        }
        return it->second.second;
    };
    const auto& rl = m["retrofit_lights"];
    const Bytes* light = source(rl["clone"].str, "Light");
    if (!light) return false;
    for (auto& [name, v] : rl["lights"].obj)
        items.push_back(clone_item(*light, name, v["at"][0].d(), v["at"][1].d()));
    for (auto& [name, v] : m["retrofit_triggers"].obj) {
        if (name == "_") continue;
        const Bytes* src = source(v["clone"].str, "Trigger");
        if (!src) return false;
        Bytes item = clone_item(*src, name, v["at"][0].d(), v["at"][1].d());
        std::map<string, Bytes> fields;
        if (v.get("surface")) {
            const string& sf = v["surface"].str;
            const uint32_t n = uint32_t(sf.size());
            fields["SURF"] = Bytes(reinterpret_cast<const char*>(&n), 4) + sf;
        }
        if (v.get("radius")) {
            const float r = float(v["radius"].d());
            fields["RADI"] = Bytes(reinterpret_cast<const char*>(&r), 4);
        }
        if (v.get("shape")) {
            const int32_t sh = v["shape"].i();
            fields["SHAP"] = Bytes(reinterpret_cast<const char*>(&sh), 4);
        }
        if (!fields.empty() && (item = set_fields(item, fields, err)).empty()) return false;
        items.push_back(item);
    }
    for (auto& [name, v] : m["retrofit_timers"].obj) {
        if (name == "_") continue;
        const Bytes* src = source(v["clone"].str, "Timer");
        if (!src) return false;
        const int32_t on = 1, iv = v["interval_ms"].i();
        Bytes item = set_fields(clone_item(*src, name, 0, 0),
                                {{"TMON", Bytes(reinterpret_cast<const char*>(&on), 4)},
                                 {"TMIN", Bytes(reinterpret_cast<const char*>(&iv), 4)}},
                                err);
        if (item.empty()) return false;
        items.push_back(item);
    }
    return true;
}

}  // namespace

Bytes mute_music(const Bytes& script, std::vector<string>& rep) { return quiet_music(script, rep); }
std::map<string, Bytes> mute_sounds(const Table& t, const json::Value& m, std::vector<string>& rep) {
    return quiet_sounds(t, m, rep);
}

bool detect(const Bytes& script, const json::Value& m) {
    const string low = lower(script);
    for (auto& w : m["detect"].arr)
        if (!has(low, lower(w.str).c_str())) return false;
    for (auto& w : m["detect_not"].arr)
        if (has(low, lower(w.str).c_str())) return false;
    return m["detect"].size() > 0;
}

bool patch_godzilla(const Table& t, const json::Value& m, Patched& out, string& err) {
    out.script = quiet_music(patch_script(t.script(), m, out.report), out.report);
    out.streams = quiet_sounds(t, m, out.report);
    return retrofit_items(t, m, out.items, err);
}

}  // namespace unspike::vpx
