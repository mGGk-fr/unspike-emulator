// patch_beatles.cpp - a C++ port of spike2-vpx's patch_beatles.py (MIT, (c) D.
// Vanderburgh, A. J. Bergh), for UnSpike: "The Beatles" (Original 2018) v007,
// rewired from Stern's 1980 Seawitch ROM (seawitfp) to the SPIKE 2 game
// running Stern's Beatles.
//
// WHAT CHANGES, all of it driven by compat/vpx/beatles.vpxmap.json:
//
//   script   controller.vbs + stern.vbs -> UnSpike.vbs (UnSpike.Controller), the
//            cabinet switches set to beatles' ids (the upper flippers' buttons
//            close with the lower ones, as on the machine);
//            every switch edge -> its SPIKE 2 id + 1000; the tribute's own
//            targets and triggers that sent nothing send theirs (`switch_subs`);
//            the solenoid block -> the SPIKE 2 coils; the upper flippers on
//            their own coils; the auto plunger fires the plunger;
//            the trough -> a cvpmBallStack on TROUGH 1..6 + JAM with the four
//            balls the game counts;
//            the top magnet follows MAGNET-TOP, a new record magnet
//            MAGNET-RECORD (a pull, not a grab), the record turns on its
//            motor's outputs and spins up while the magnet holds the ball;
//            UpdateLamps is regenerated: every insert on its Stern LED, the
//            flasher domes and spinner flashes on theirs;
//            the tribute's own rules are emptied (`quiet_subs`), and PinUP
//            Player is off: the real game scores, and its LCD is the display.
//   objects  the JACKPOT insert (cloned from l52), the record magnet's trigger
//            (cloned from TurnTable) and PadTestTimer.
//   sounds   as patch_godzilla (vpxsounds.py).
//
// Everything else - art, physics, sounds kept for the playfield, animations -
// is the author's.
#include <algorithm>
#include <set>

#include "patch_rom.h"
#include "patch_shadow.h"
#include "textutil.h"

namespace unspike::vpx {
namespace {

using namespace txt;
void player_hwnd(Strs& lines);
constexpr int LAMP_ARRAY = 3000;  // lamp numbers run to 1000 + 9 * 100 + 63

int lamp_num(const json::Value& leds) { return 1000 + leds[0][0].i() * 100 + leds[0][1].i(); }

Strs gen_sol_callbacks(const json::Value& m) {
    Strs out = {"'---- UnSpike: SPIKE 2 coils, numbered as beatles.vpxmap.json `solenoids` says"};
    static const std::map<string, string> consts = {{"SolRFlipper", "sLRFlipper"}, {"SolLFlipper", "sLLFlipper"},
                                                    {"SolULFlipper", "sULFlipper"}, {"SolURFlipper", "sURFlipper"}};
    entries(m["solenoids"], [&](const string& num, const json::Value& s) {
        if (!truthy(s.get("callback"))) return;
        const string& cb = s["callback"].str;
        auto c = consts.find(cb);
        out.push_back(fmt("SolCallback(%s) = \"%s\"          ' %s", (c == consts.end() ? num : c->second).c_str(), cb.c_str(),
                          s["name"].str.c_str()));
    });
    return out;
}

int sol_for_magnet(const json::Value& m, const char* magnet) {
    int found = -1;
    entries(m["solenoids"], [&](const string& num, const json::Value& s) {
        if (found < 0 && s["magnet"].str == magnet) found = atoi(num.c_str());
    });
    return found;
}

// NFadeL per insert; lights sharing a number are NFadeLm and come FIRST
// (NFadeL steps the fading state, NFadeLm only reads it).
Strs gen_update_lamps(const json::Value& m) {
    std::vector<std::pair<int, std::vector<std::pair<string, string>>>> by_num;  // in first-seen order
    auto add = [&](int num, const string& light, const string& name) {
        for (auto& e : by_num)
            if (e.first == num) { e.second.push_back({light, name}); return; }
        by_num.push_back({num, {{light, name}}});
    };
    entries(m["lamps"], [&](const string& light, const json::Value& v) { add(lamp_num(v["leds"]), light, v["name"].str); });
    for (auto& [light, v] : m["retrofit_lights"]["lights"].obj) add(lamp_num(v["leds"]), light, v["name"].str);
    Strs out = {"\t'---- UnSpike: every insert on its SPIKE 2 LED (1000 + node * 100 + index)"};
    for (auto& [num, lights] : by_num) {
        for (size_t k = 1; k < lights.size(); k++)
            out.push_back(fmt("\tNFadeLm %d, %s    ' %s", num, lights[k].first.c_str(), lights[k].second.c_str()));
        out.push_back(fmt("\tNFadeL %d, %s    ' %s", num, lights[0].first.c_str(), lights[0].second.c_str()));
    }
    out.push_back("\t'---- what the table shows with something other than a Light");
    entries(m["lamp_calls"], [&](const string&, const json::Value& v) {
        const int n = lamp_num(v["leds"]);
        const string call = py(v["call"]), arg = py(v["arg"]);
        out.push_back(fmt("\tSelect Case FadingLevel(%d)    ' %s", n, v["name"].str.c_str()));
        out.push_back(fmt("\t\tCase 4 : %s %s, 0 : FadingLevel(%d) = 0", call.c_str(), arg.c_str(), n));
        out.push_back(fmt("\t\tCase 5 : %s %s, 1 : FadingLevel(%d) = 1", call.c_str(), arg.c_str(), n));
        out.push_back("\tEnd Select");
    });
    return out;
}

Strs cabinet_lines(const json::Value& m) {
    const auto& c = m["cabinet"];
    return {
        "' ---- UnSpike: beatles' cabinet (switch_list.txt ids + 1000); UnSpike.vbs",
        "' ---- carries godzilla_le's, so the ones that differ are set here",
        fmt("swStartButton = %d : swTilt = %d : swSlamTilt = %d", c["start"].i(), c["tilt"].i(), c["slam"].i()),
        "swLaunch = 0   ' no Action button: the plunger is the player's",
        fmt("swLLFlip = %d : swLRFlip = %d : swULFlip = %d : swURFlip = %d", c["left_flipper"].i(), c["right_flipper"].i(),
            c["up_left_flipper"].i(), c["up_right_flipper"].i()),
        fmt("swCoin1 = %d : swCoin2 = %d : swCoin3 = %d", c["coin1"].i(), c["coin2"].i(), c["coin3"].i()),
    };
}

// A switch object's sub head as the map's `switch_subs` says: a pulse or a held switch.
Strs switch_sub_head(const string& name, const string& args, const json::Value& v) {
    const bool pulse = v.get("pulse") != nullptr;
    const int sid = 1000 + (pulse ? v["pulse"].i() : v["hold"].i());
    const string edge = pulse ? fmt("vpmTimer.PulseSw %d", sid) : fmt("Controller.Switch(%d) = 1", sid);
    return {"Sub " + name + args, "\t" + edge + "    ' " + v["name"].str};
}

bool patch_script(const string& src, const json::Value& m, string& text, Strs& rep, string& err) {
    Strs lines = split(replace_all(src, "\r\n", "\n"));
    std::map<int, int> rewrite;
    entries(m["switch_rewrite"], [&](const string& k, const json::Value& v) { rewrite[atoi(k.c_str())] = v.i(); });
    std::map<string, int> by_obj;
    entries(m["switch_by_object"], [&](const string& k, const json::Value& v) { by_obj[lower(k)] = v.i(); });
    std::map<string, std::pair<string, const json::Value*>> subs_by;
    entries(m["switch_subs"], [&](const string& k, const json::Value& v) { subs_by[lower(k)] = {k, &v}; });
    std::set<string> quiet;
    for (auto& s : m["quiet_subs"]["subs"].arr) quiet.insert(lower(s.str));
    const string pup = pup_class(lines, rep, false);

    static const std::regex re_sub(R"(^(?:public\s+|private\s+)?sub\s+([A-Za-z0-9_]+)\s*(\([^)]*\))?)", RI);
    static const std::regex re_sw(R"((PulseSw\s*\(?\s*|Controller\.Switch\s*\(\s*)(\d+)(\s*\)?))", RI);
    static const std::regex re_drop(R"(^(\s*dt\w*\.InitDrop\s+Array\([^)]*\)\s*,\s*Array\()([^)]*)(\).*)$)", RI);
    static const std::regex re_flip(R"(:\s*(LeftFlipper1|RightFlipper1)\.RotateTo(End|Start))", RI);
    static const std::regex re_oneline(R"(:\s*end\s+sub\s*$)");
    static const std::regex re_rom(R"x(cgamename\s*=\s*"([^"]*)")x");
    static const std::regex re_exit(R"(^sub\s+table1?_exit\b)");
    static const std::regex re_stop(R"(\bController\.Stop\b)", RI);
    static const std::regex re_solcb(R"(^solcallback\s*\()");
    static const std::regex re_forx(R"(^for x = 0 to 200$)");
    static const std::regex re_eqn(R"(=\s*\d+)");
    static const std::regex re_haspup(R"(^dim\s+haspup\s*:\s*haspup\s*=\s*true)");
    static const std::regex re_keys(R"(^sub\s+table1_key(down|up)\b)");

    // a table that nudges from its own key handler keeps its nudge; else PadNudgeKey (issue #10)
    static const std::regex re_nudge(R"(\bif\s+keycode\s*=\s*(left|right|center)tiltkey\b)", RI);
    const bool own_nudge = std::any_of(lines.begin(), lines.end(), [](const string& l) {
        const size_t q = l.find('\'');
        return std::regex_search(q == string::npos ? l : l.substr(0, q), re_nudge);
    });

    Strs out;
    string cur;   // the sub being walked: its lowered name ("" none)
    enum { NONE, QUIET, REPLACE, LAMPS } mode = NONE;
    Strs held;    // a replaced sub's original body (for `keep`)
    std::set<string> seen_subs;
    bool sol_done = false;
    int dropped = 0, quieted = 0, replaced = 0;

    for (const string& raw : lines) {
        string line = rstrip_cr(raw);
        const string s = strip(line), low = lower(s);
        std::smatch msub;
        const bool is_sub = match(s, re_sub, &msub);
        const bool one_line = is_sub && search(low, re_oneline);
        const bool is_end = low == "end sub" || starts(low, "end sub ") || starts(low, "end sub'");

        // ---- inside a sub being emptied or replaced: its End Sub closes it
        if (mode != NONE) {
            if (is_end) {
                if (mode == QUIET) {
                    out.push_back("End Sub");
                } else if (mode == REPLACE) {
                    if (truthy(subs_by[cur].second->get("keep"))) append(out, held);
                    out.push_back("End Sub");
                } else {
                    append(out, gen_update_lamps(m));
                    out.push_back(line);
                }
                mode = NONE;
                cur.clear();
                held.clear();
            } else if (mode == REPLACE) {
                held.push_back(line);
            }
            continue;
        }

        if (is_sub) {
            const string name = msub[1].str(), args = msub[2].matched ? msub[2].str() : "";
            cur = lower(name);
            seen_subs.insert(cur);
            if (quiet.count(cur)) {
                quieted++;
                out.push_back("Sub " + name + args + "    ' UnSpike: the tribute's own rules; the game's now");
                if (one_line) {
                    out.push_back("End Sub");
                    cur.clear();
                } else {
                    mode = QUIET;
                }
                continue;
            }
            if (subs_by.count(cur)) {
                replaced++;
                append(out, switch_sub_head(name, args, *subs_by[cur].second));
                if (one_line) {
                    out.push_back("End Sub");
                    cur.clear();
                } else {
                    mode = REPLACE;
                }
                continue;
            }
            if (cur == "updatelamps") {
                out.push_back(line);
                mode = LAMPS;
                continue;
            }
        }
        if (is_end) cur.clear();

        // ---- the header: our system script, our title
        if (starts(low, "executeglobal gettextfile(\"controller.vbs\")")) {
            out.push_back("ExecuteGlobal GetTextFile(\"UnSpike.vbs\")");
            continue;
        }
        if (starts(low, "if err then msgbox \"you need the controller.vbs")) {
            out.push_back("If Err Then MsgBox \"You need UnSpike.vbs beside this table (UnSpike's vpx folder)\"");
            continue;
        }
        if (starts(low, "const cgamename=")) {
            out.push_back(fmt("Const cGameName=\"%s\",UseSolenoids=2,UseLamps=0,UseGI=0,"
                              "SSolenoidOn=\"SolOn\",SSolenoidOff=\"SolOff\",SCoin=\"coin\"",
                              m["title"].str.c_str()));
            std::smatch r;
            if (search(low, re_rom, &r)) out.push_back("PadB2SName = \"" + r[1].str() + "\"");  // the backglass knows the table by its ROM
            out.push_back("Dim mRecordMagnet, padMotor(1)");
            continue;
        }
        if (starts(low, "loadvpm ")) {
            out.push_back("LoadVPM \"01000000\",\"UnSpike.vbs\",3.10");
            append(out, cabinet_lines(m));
            continue;
        }
        if (match(low, re_exit) && has(low, "controller.stop")) {
            out.push_back(std::regex_replace(line, re_stop, "Controller.Stop : PadStopB2S", std::regex_constants::format_first_only));
            continue;
        }

        // ---- solenoid callbacks: Seawitch's go, ours come (once)
        if (match(low, re_solcb)) {
            if (!sol_done) {
                sol_done = true;
                append(out, gen_sol_callbacks(m));
            }
            continue;
        }

        // ---- the upper flippers flip on their own coils
        if (cur == "sollflipper" || cur == "solrflipper") line = std::regex_replace(line, re_flip, "");

        // ---- lamp arrays big enough for the Stern numbers
        if (starts(low, "dim ") && has(low, "(200)") && (has(low, "lampstate") || has(low, "flash"))) {
            out.push_back(replace_all(line, "(200)", fmt("(%d)", LAMP_ARRAY)));
            continue;
        }
        if (match(low, re_forx)) {
            out.push_back(replace_all(line, "200", std::to_string(LAMP_ARRAY)));
            continue;
        }

        // ---- the trough: the game's own ball count on the machine's switches
        if (starts(low, "bstrough.initnotrough")) {
            const string ld = lead(line);
            string sw = ld + "bsTrough.InitSw 0,";
            bool first = true;
            for (auto& x : m["switch_holds"]["trough"].arr) {
                sw += (first ? "" : ",") + fmt("1%03d", x.i());
                first = false;
            }
            out.push_back(sw);
            out.push_back(ld + "bsTrough.InitKick ballrelease, 90, 4");
            out.push_back(ld + fmt("bsTrough.Balls = %d", m["switch_holds"]["balls"].i()));
            out.push_back(ld + "superjlock.IsDropped = True   ' the tribute's lock post: no lock on the machine");
            continue;
        }
        if (starts(low, "vpmnudge.tiltswitch")) {
            out.push_back(std::regex_replace(line, re_eqn, fmt("= %d", m["cabinet"]["tilt"].i())));
            continue;
        }

        // ---- PinUP Player off: the game's LCD is the display
        if (match(low, re_haspup)) {
            out.push_back("Dim HasPup:HasPuP = False   ' UnSpike: the game's own LCD is the display");
            continue;
        }
        if (low == "dim puplayer") {
            out.push_back(line);
            out.push_back("Set PuPlayer = New PadNoPuP");
            continue;
        }

        // ---- the keys: Stern's upper flippers share the lower ones' buttons
        if (match(low, re_keys)) {
            out.push_back(line);
            const char* on = has(low, "keydown") ? "True" : "False";
            const auto& c = m["cabinet"];
            out.push_back(fmt("\tIf KeyCode = LeftFlipperKey Then Controller.Switch(%d) = %s : vpmFlips.FlipUL %s",
                              c["up_left_flipper"].i(), on, on));
            out.push_back(fmt("\tIf KeyCode = RightFlipperKey Then Controller.Switch(%d) = %s : vpmFlips.FlipUR %s",
                              c["up_right_flipper"].i(), on, on));
            // the table hands its tilt keys to vpmKeyDown, which never nudged (issue #10)
            if (has(low, "keydown") && !own_nudge) out.push_back("\tPadNudgeKey KeyCode   ' UnSpike.vbs: the nudge keys");
            continue;
        }

        // ---- switch numbers
        std::smatch mo;
        if (match(line, re_drop, &mo)) {
            Strs nums;
            for (auto& n : split(mo[2].str(), ',')) {
                auto f = rewrite.find(atoi(strip(n).c_str()));
                const int sid = f == rewrite.end() ? 0 : f->second;
                nums.push_back(sid ? std::to_string(1000 + sid) : "0");
            }
            line = mo[1].str() + join(nums, ", ") + mo[3].str();
        } else {
            line = sub_fn(line, re_sw, [&](const std::smatch& mm) {
                const string digits = mm[2].str();
                const int n = digits.size() > 6 ? 1000000 : atoi(digits.c_str());
                if (n >= 1000) return mm[0].str();
                auto o = by_obj.find(cur);
                int sid;
                if (o != by_obj.end()) {
                    sid = o->second;
                } else {
                    auto f = rewrite.find(n);
                    sid = f == rewrite.end() ? 0 : f->second;
                }
                if (sid == 0) dropped++;
                return mm[1].str() + std::to_string(sid ? 1000 + sid : 0) + mm[3].str();
            });
        }
        out.push_back(line);
    }

    // ---- held switches whose release the table never sent
    Strs tail = {"", "", "'" + string(70, '='), "'==== UnSpike: the SPIKE 2 game drives this table (spike2-vpx's patch_beatles.py)",
                 "'" + string(70, '=')};
    static const std::regex re_hit(R"(_hit$)", RI);
    entries(m["switch_subs"], [&](const string& k, const json::Value& v) {
        if (!v.get("hold")) return;
        const string un = std::regex_replace(k, re_hit, "_UnHit");
        if (!seen_subs.count(lower(un))) tail.push_back(fmt("Sub %s : Controller.Switch(%d) = 0 : End Sub", un.c_str(), 1000 + v["hold"].i()));
    });
    const int rec_n = sol_for_magnet(m, "mRecordMagnet"), top_n = sol_for_magnet(m, "MagnetW2");
    if (rec_n < 0 || top_n < 0) {
        err = "the map has no solenoid for the record or the top magnet";
        return false;
    }
    const json::Value& rec = m["solenoids"][std::to_string(rec_n).c_str()];
    for (const char* l : {"", "Sub SolULFlipper(Enabled)", "\tIf Enabled Then", "\t\tLeftFlipper1.RotateToEnd", "\tElse",
                          "\t\tLeftFlipper1.RotateToStart", "\tEnd If", "End Sub", "Sub SolURFlipper(Enabled)", "\tIf Enabled Then",
                          "\t\tRightFlipper1.RotateToEnd", "\tElse", "\t\tRightFlipper1.RotateToStart", "\tEnd If", "End Sub", "",
                          "Sub PadAutoPlunger(Enabled)   ' AUTO PLUNGER: the plunger fires itself", "\tIf Enabled Then",
                          "\t\tPlunger.AutoPlunger = True : Plunger.Pullback : Plunger.Fire",
                          "\t\tPlaySound SoundFX(\"plunger\",DOFContactors)", "\t\tPlunger.AutoPlunger = False", "\tEnd If", "End Sub", "",
                          "' the magnets: the top one on MAGNET-TOP, the record's on MAGNET-RECORD;",
                          "' the record's pulls without grabbing (the game only pulses it)"})
        tail.push_back(l);
    tail.push_back(fmt("MagnetW2.Solenoid = %d", top_n));
    tail.push_back("Set mRecordMagnet = New cvpmMagnet");
    tail.push_back("With mRecordMagnet");
    tail.push_back(fmt("\t.InitMagnet PadRecordMagnet, %d", rec["strength"].i()));
    tail.push_back(string("\t.GrabCenter = ") + (truthy(rec.get("grab")) ? "True" : "False"));
    tail.push_back(fmt("\t.Solenoid = %d", rec_n));
    tail.push_back("\t.CreateEvents \"mRecordMagnet\"");
    tail.push_back("End With");
    tail.push_back("");
    tail.push_back("' the record turns on its motor's two outputs (MOTOR A0 / A1 DRIVER), and");
    tail.push_back("' gets to speed while the magnet still holds the ball");
    tail.push_back(fmt("spinner.SpinUp = %d", m["lamp_calls"]["RecordMotorA0"]["spin_up"].i()));
    for (const char* l : {"Sub PadRecordMotor(n, v)", "\tpadMotor(n) = v", "\tspinner.SpinCW = (padMotor(1) = 0)",
                          "\tspinner.MotorOn = ((padMotor(0) + padMotor(1)) = 1)", "End Sub", "",
                          "' a flasher dome's LED: one flash of the dome as it lights", "Sub PadDome(n, v)", "\tIf v = 0 Then Exit Sub",
                          "\tSelect Case n"})
        tail.push_back(l);
    std::set<int> domes;
    entries(m["lamp_calls"], [&](const string&, const json::Value& v) {
        if (v["call"].str == "PadDome") domes.insert(v["arg"].i());
    });
    for (int d : domes) tail.push_back(fmt("\t\tCase %d : FlashLevel%d = 1 : Flasherflash%d_Timer", d, d, d));
    for (const char* l : {"\tEnd Select", "End Sub", "Sub PadShow(obj, v) : obj.Visible = (v = 1) : End Sub", "",
                          "'---- UnSpike: scripted keys for a test run: this timer reads",
                          "'---- %TEMP%\\unspike_vpx_keys.txt (one `down <code>` / `up <code>` per line,",
                          "'---- DirectInput codes) and feeds the table's own key handlers.", "Sub PadTestTimer_Timer",
                          "\tOn Error Resume Next", "\tDim fso, p, f, parts", "\tSet fso = CreateObject(\"Scripting.FileSystemObject\")",
                          "\tp = fso.GetSpecialFolder(2) & \"\\unspike_vpx_keys.txt\"", "\tIf Not fso.FileExists(p) Then Exit Sub",
                          "\tSet f = fso.OpenTextFile(p, 1)", "\tDo While Not f.AtEndOfStream",
                          "\t\tparts = Split(Trim(f.ReadLine), \" \")", "\t\tIf UBound(parts) = 1 Then",
                          "\t\t\tIf parts(0) = \"down\" Then Table1_KeyDown CInt(parts(1))",
                          "\t\t\tIf parts(0) = \"up\" Then Table1_KeyUp CInt(parts(1))", "\t\tEnd If", "\tLoop", "\tf.Close",
                          "\tfso.DeleteFile p", "End Sub"})
        tail.push_back(l);
    append(tail, split(pup));
    rep.push_back(fmt("switch edges dropped (no Stern switch): %d", dropped));
    rep.push_back(fmt("the tribute's own subs emptied: %d; switch subs rewritten: %d", quieted, replaced));
    std::set<string> missing;
    for (auto& q : quiet)
        if (!seen_subs.count(q)) missing.insert(q);
    for (auto& [k, v] : subs_by)
        if (!seen_subs.count(k)) missing.insert(k);
    if (!missing.empty()) rep.push_back("WARNING: the map names subs the script has none of: " + join(Strs(missing.begin(), missing.end()), ", "));
    append(out, tail);
    player_hwnd(out);
    text = join(out, "\n") + "\n";
    return true;
}

// padmigrate.beatles_player_script: Table1_Init's Controller.Run passes the playfield window
// (GetPlayerHWnd), before Visual Pinball 10.8 makes that window visible. A `.Run` inside
// `With Controller` counts; any other receiver's does not.
void player_hwnd(Strs& lines) {
    static const std::regex init(R"(^[ \t]*(?:(?:Public|Private)[ \t]+)?Sub[ \t]+Table1_Init\b)", RI);
    static const std::regex endsub(R"(^[ \t]*End[ \t]+Sub\b)", RI);
    static const std::regex with(R"(With[ \t]+(.+))", RI);
    static const std::regex endwith(R"(End[ \t]+With)", RI);
    static const std::regex run(R"(^([ \t]*Controller\.Run)(?=[ \t]*(?:['\:]|\r?$)))", RI);
    static const std::regex run_with(R"(^([ \t]*(?:Controller)?\.Run)(?=[ \t]*(?:['\:]|\r?$)))", RI);
    size_t i = 0;
    while (i < lines.size() && !std::regex_search(lines[i], init)) i++;
    if (i == lines.size()) return;
    Strs receivers;
    for (i++; i < lines.size() && !std::regex_search(lines[i], endsub); i++) {
        const string stmt = strip(lines[i].substr(0, lines[i].find('\'')));
        std::smatch mo;
        if (std::regex_match(stmt, mo, with)) receivers.push_back(lower(mo[1].str()));
        else if (!receivers.empty() && std::regex_match(stmt, endwith)) receivers.pop_back();
        else
            lines[i] = std::regex_replace(lines[i], !receivers.empty() && receivers.back() == "controller" ? run_with : run, "$1 GetPlayerHWnd",
                                          std::regex_constants::format_first_only);
    }
}

// New GameItem streams: the lights, the record magnet's trigger, the timer.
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
    for (auto& [name, v] : rl["lights"].obj) items.push_back(clone_item(*light, name, v["at"][0].d(), v["at"][1].d()));
    bool ok = true;
    entries(m["retrofit_triggers"], [&](const string& name, const json::Value& v) {
        if (!ok) return;
        const Bytes* src = source(v["clone"].str, "Trigger");
        if (!src) { ok = false; return; }
        Bytes item = clone_item(*src, name, v["at"][0].d(), v["at"][1].d());
        if (truthy(v.get("radius")) && (item = set_fields(item, {{"RADI", f32(float(v["radius"].d()))}}, err)).empty()) {
            ok = false;
            return;
        }
        items.push_back(item);
    });
    entries(m["retrofit_timers"], [&](const string& name, const json::Value& v) {
        if (!ok) return;
        const Bytes* src = source(v["clone"].str, "Timer");
        if (!src) { ok = false; return; }
        Bytes item = set_fields(clone_item(*src, name, 0, 0), {{"TMON", i32(1)}, {"TMIN", i32(v["interval_ms"].i())}}, err);
        if (item.empty()) { ok = false; return; }
        items.push_back(item);
    });
    return ok;
}

}  // namespace

bool patch_beatles(const Table& t, const json::Value& m, Patched& out, std::string& err) {
    string text;
    if (!patch_script(t.script(), m, text, out.report, err)) return false;
    out.script = mute_music(text, out.report);
    out.streams = mute_sounds(t, m, out.report);
    return retrofit_items(t, m, out.items, err);
}

}  // namespace unspike::vpx
