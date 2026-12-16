// patch_metallica.cpp - a C++ port of spike2-vpx's patch_metallica_spike.py (MIT,
// (c) D. Vanderburgh, A. J. Bergh), for UnSpike: VPW's "Metallica Premium
// Monsters (Stern 2013)" 2.0.2, rewired from Stern's SAM ROM (mtl_180h) to the
// SPIKE 2 game running Metallica Remastered (metallica_spike), the same playfield.
//
// WHAT CHANGES, all of it driven by compat/vpx/metallica_spike.vpxmap.json:
//
//   script   controller.vbs + sam.VBS -> UnSpike.vbs (UnSpike.Controller), with
//            this title's flipper buttons; GameName metallica_spike;
//            UseSolenoids 2 (fast flips on the controller's game-on solenoid),
//            UseLamps 0, UseVPMModSol 0 (the controller reports 0/1);
//            every literal switch number -> its SPIKE 2 id + 1000 (the target
//            helpers' computed `Switchid mod 100` go through the map's
//            switch_rewrite in the controller); the drop bank's writes, computed
//            and literal, from SAM's raised = 1 to SPIKE's logical dropped = 1;
//            the flipper callbacks move to core.vbs's flipper Consts; the SAM
//            fast-flip init goes; the coffin magnet follows the Mag Sensor
//            board's mode (GetMech) and its status switches; the lamp block:
//            every insert and RGB channel on its SPIKE 2 LED, the flashers (LEDs
//            on SPIKE 2) calling the table's own SolModCallback subs, the white
//            GI switched on; the lockbar key presses the Action button;
//            PadTestTimer for scripted keys.
//   objects  one Timer (PadTestTimer, cloned from UpdateTroughTimer).
//   sounds   as patch_godzilla (vpxsounds.py).
//
// Everything else - art, physics, the physical trough, the toys - is VPW's.
#include <set>

#include "batch_script.h"
#include "patch_rom.h"
#include "textutil.h"

namespace unspike::vpx {
namespace {

using namespace txt;

bool at_line_start(const string& s, size_t i) { return i == 0 || s[i - 1] == '\n'; }

// the drop bank's SAM switch numbers: (?im)^\s*set\s+\w+\s*=\s*\(\s*new\s+droptarget\s*\)\s*\([^,]*,[^,]*,[^,]*,\s*(\d+)
std::set<int> drop_switches(const string& src) {
    static const std::regex re(R"(\s*set\s+\w+\s*=\s*\(\s*new\s+droptarget\s*\)\s*\([^,]*,[^,]*,[^,]*,\s*(\d+))", RI);
    std::set<int> out;
    size_t from = 0;  // findall goes on after a match
    for (size_t i = 0; i < src.size(); i++) {
        if (i < from || !at_line_start(src, i)) continue;
        std::smatch mm;
        if (std::regex_search(src.begin() + long(i), src.end(), mm, re, std::regex_constants::match_continuous)) {
            out.insert(atoi(mm[1].str().c_str()));
            from = i + size_t(mm.length(0));
        }
    }
    return out;
}

// (?ims)^([ \t]*Sub sw63_(?:Hit|unHit)[ \t]*)\r?\n.*?^[ \t]*End Sub\b -> \1 + the ball-presence body
string sw63_handlers(const string& src, int& count) {
    static const std::regex head(R"(([ \t]*Sub sw63_(?:Hit|unHit)[ \t]*)\r?\n)", RI);
    static const std::regex end(R"([ \t]*End Sub\b)", RI);
    string out;
    size_t last = 0;
    count = 0;
    for (size_t i = 0; i < src.size();) {
        std::smatch h;
        if (at_line_start(src, i) && std::regex_search(src.begin() + long(i), src.end(), h, head, std::regex_constants::match_continuous)) {
            size_t p = i + size_t(h.length(0));
            bool found = false;
            std::smatch e;
            for (; p <= src.size(); p++) {
                if (!at_line_start(src, p)) continue;
                if (std::regex_search(src.begin() + long(p), src.end(), e, end, std::regex_constants::match_continuous)) {
                    found = true;
                    break;
                }
            }
            if (found) {
                out += src.substr(last, i - last) + h[1].str() + "\n\tController.Switch(63) = (sw63.BallCntOver > 0)\nEnd Sub";
                last = i = p + size_t(e.length(0));
                count++;
                continue;
            }
        }
        const size_t n = src.find('\n', i);
        if (n == string::npos) break;
        i = n + 1;
    }
    return out + src.substr(last);
}

int lamp_num(const json::Value& led) { return 1000 + led[0].i() * 100 + led[1].i(); }

Strs gen_lamp_block(const json::Value& m) {
    std::map<int, Strs> lights, subs;
    for (auto& [name, v] : m["lamps"].obj) {
        if (name == "_") continue;
        const int num = lamp_num(v["leds"][0]);
        if (truthy(v.get("sub"))) subs[num].push_back(v["sub"].str);
        else lights[num].push_back(name);
    }
    Strs out = {"", "",
                "'---- UnSpike: the machine's lamps (metallica_spike.vpxmap.json `lamps`): number",
                "'     1000 + node * 100 + LED index; core.vbs calls LampCallback every tick",
                "'     with UseLamps = 0, and this reads ChangedLamps itself. A flasher is an",
                "'     LED on SPIKE 2: its number calls the table's own SolModCallback sub.",
                "Dim PadLamps : Set PadLamps = CreateObject(\"Scripting.Dictionary\")",
                "Dim PadFlash : Set PadFlash = CreateObject(\"Scripting.Dictionary\")",
                "Dim PadLampState : Set PadLampState = CreateObject(\"Scripting.Dictionary\")",
                "Sub PadLampsInit"};
    for (auto& [num, l] : lights) out.push_back(fmt("\tPadLamps.Add \"%d\", Array(", num) + join(l, ", ") + ")");
    for (auto& [num, l] : subs) {
        Strs refs;
        for (auto& s : l) refs.push_back("GetRef(\"" + s + "\")");
        out.push_back(fmt("\tPadFlash.Add \"%d\", Array(", num) + join(refs, ", ") + ")");
    }
    for (const char* l : {"End Sub", "Sub PadUpdateLamps", "\tDim chg, ii, o, k", "\tchg = Controller.ChangedLamps",
                          "\tIf IsEmpty(chg) Then Exit Sub", "\tFor ii = 0 To UBound(chg)", "\t\tk = CStr(chg(ii, 0))",
                          "\t\tIf PadLamps.Exists(k) Then", "\t\t\tPadLampState(k) = chg(ii, 1)",
                          "\t\t\tFor Each o In PadLamps(k) : o.State = chg(ii, 1) : Next", "\t\tEnd If",
                          "\t\tIf PadFlash.Exists(k) Then", "\t\t\tFor Each o In PadFlash(k) : o chg(ii, 1) : Next", "\t\tEnd If",
                          "\tNext", "End Sub", "Sub PadDumpLamps(path)   ' the test hook's `lamps <file>`: every mapped light's state",
                          "\tDim fso, f, k, o", "\tSet fso = CreateObject(\"Scripting.FileSystemObject\")",
                          "\tSet f = fso.CreateTextFile(path & \".tmp\", True)", "\tFor Each k In PadLamps.Keys",
                          "\t\tFor Each o In PadLamps(k) : f.WriteLine k & \" \" & o.Name & \" \" & o.State : Next", "\tNext",
                          "\tf.Close", "\tIf fso.FileExists(path) Then fso.DeleteFile path", "\tfso.MoveFile path & \".tmp\", path",
                          "End Sub"})
        out.push_back(l);
    return out;
}

Strs gen_test_timer() {
    return {"",
            "'---- UnSpike: scripted keys for a test run. Visual Pinball polls its keyboard",
            "'---- itself, so a test cannot hand it a key from outside; this timer reads",
            "'---- %TEMP%\\unspike_vpx_keys.txt (one `down <code>` / `up <code>` per line,",
            "'---- DirectInput codes: 2 = Start, 42 = left flipper, 54 = right, 28 = plunger,",
            "'---- 56 = lockbar / Action; `lamps <file>` dumps the lights) and feeds the",
            "'---- table's own key handlers, then deletes the file.",
            "'---- It also re-sends the table's held switches every two seconds",
            "'---- (PadSync): a switch set before the controller attaches to the run",
            "'---- (Table_Init's trough, the drop targets' state, the grave marker",
            "'---- at its top) never reaches the game. TROUGH 5 / 6 are two balls",
            "'---- the table does not have: Metallica Remastered is a six-ball game",
            "'---- and refuses a Start with four (on four, Start went to",
            "'---- \"choose your mode of play\" and ball search; on six, Ball 1). So",
            "'---- the game counts the table's four plus two, and a multiball wanting",
            "'---- a fifth ball out waits for it.",
            "Dim PadSyncTick : PadSyncTick = 0",
            "Sub PadSync",
            "\tDim i",
            "\tController.Switch(1070) = 1 : Controller.Switch(1071) = 1 : Controller.Switch(1076) = 0",
            "\tController.Switch(1075) = (sw21.BallCntOver > 0)",
            "\tController.Switch(1074) = (sw20.BallCntOver > 0)",
            "\tController.Switch(1073) = (sw19.BallCntOver > 0)",
            "\tController.Switch(1072) = (sw18.BallCntOver > 0)",
            "\tFor i = 0 To UBound(DTArray)",
            "\t\tController.Switch(DTArray(i).sw) = DTArray(i).isDropped   ' UnSpike: dropped closes the Spike switch",
            "\tNext",
            "\tController.Switch(1093) = (CrossPos >= CrossMax)",
            "\tController.Switch(1092) = (CrossPos <= CrossMin)",
            "End Sub",
            "Sub PadTestTimer_Timer",
            "\tOn Error Resume Next",
            "\tDim fso, p, f, parts",
            "\tPadSyncTick = PadSyncTick + 1",
            "\tIf PadSyncTick >= 20 Then",
            "\t\tPadSyncTick = 0",
            "\t\tPadSync",
            "\tEnd If",
            "\tSet fso = CreateObject(\"Scripting.FileSystemObject\")",
            "\tp = fso.GetSpecialFolder(2) & \"\\unspike_vpx_keys.txt\"",
            "\tIf Not fso.FileExists(p) Then Exit Sub",
            "\tSet f = fso.OpenTextFile(p, 1)",
            "\tDo While Not f.AtEndOfStream",
            "\t\tparts = Split(Trim(f.ReadLine), \" \")",
            "\t\tIf UBound(parts) = 1 Then",
            "\t\t\tIf parts(0) = \"down\" Then Table_KeyDown CInt(parts(1))",
            "\t\t\tIf parts(0) = \"up\" Then Table_KeyUp CInt(parts(1))",
            "\t\t\tIf parts(0) = \"lamps\" Then PadDumpLamps parts(1)",
            "\t\tEnd If",
            "\tLoop",
            "\tf.Close",
            "\tfso.DeleteFile p",
            "End Sub"};
}

Strs gen_magnet_timer(const json::Value& m) {
    return {
        "",
        "' Node 10 mode 3 arms the physical magnet; the success switch follows a captured ball.",
        "Dim PadMagnetMode : PadMagnetMode = -1",
        "Dim PadMagnetGrabbed : PadMagnetGrabbed = False",
        "Dim PadCoffinDown : PadCoffinDown = False",
        "Sub PadUpdateMagnetPower()",
        "\tIf Not IsObject(HMag) Then Exit Sub",
        "\tDim grabbing : grabbing = (PadMagnetMode = 3 And Not PadCoffinDown)",
        "\tHMag.GrabCenter = grabbing",
        "\tHMag.MagnetOn = grabbing",
        "End Sub",
        "Sub PadMagnetTimer_Timer()",
        "\tIf Not IsObject(HMag) Then Exit Sub",
        "\tDim mode, grabbing, grabbed, ball, dx, dy",
        "\tmode = Controller.GetMech(" + py(m["magnet_mode_mech"]) + ")",
        "\tgrabbing = (mode = 3 And Not PadCoffinDown)",
        "\tIf mode <> PadMagnetMode Then",
        "\t\tPadMagnetMode = mode",
        "\t\tPadUpdateMagnetPower",
        "\t\t' 1103/1104 are the Mag Sensor board's STATUS, not the mode. Read off the game's",
        "\t\t' Magnet + Lock Sequence Test: 0 Set to Idle, 1 Ready to Detect, 2 Grabbing,",
        "\t\t' 3 Invalid Mag Status (what mirroring mode 3 sent, so no lock ever finished).",
        "\t\tDim st : st = 0",
        "\t\tIf mode = 1 Or mode = 2 Then st = 1",
        "\t\tIf mode = 3 Then st = 2",
        "\t\tController.Switch(1103) = ((st And 1) <> 0)",
        "\t\tController.Switch(1104) = ((st And 2) <> 0)",
        "\tEnd If",
        "\t' Ignore physics jitter after a successful grab until the ball leaves or is released.",
        "\tIf PadMagnetGrabbed And grabbing And sw63.BallCntOver > 0 Then Exit Sub",
        "\tgrabbed = False",
        "\tIf grabbing Then",
        "\t\tFor Each ball In HMag.Balls",
        "\t\t\tdx = ball.X - HMag.X : dy = ball.Y - HMag.Y",
        "\t\t\tIf dx * dx + dy * dy <= 1 And ball.VelX ^ 2 + ball.VelY ^ 2 <= 1 Then",
        "\t\t\t\tgrabbed = True",
        "\t\t\t\tExit For",
        "\t\t\tEnd If",
        "\t\tNext",
        "\tEnd If",
        "\tIf grabbed <> PadMagnetGrabbed Then",
        "\t\tController.Switch(1102) = grabbed",
        "\t\tPadMagnetGrabbed = grabbed",
        "\tEnd If",
        "End Sub",
    };
}

bool patch_script(string src, const json::Value& m, string& text, Strs& rep, string& err) {
    std::map<int, int> rewrite;
    for (auto& [k, v] : m["switch_rewrite"].obj)
        if (k != "_") rewrite[atoi(k.c_str())] = v.i();
    static const std::regex sw_re(R"(((?:Controller\.Switch|PulseSw)\s*\(?\s*)(\d+)\b)", RI);
    const auto& cab = m["cabinet"];
    Strs out;
    std::set<string> seen;
    int rewritten = 0, dropped = 0;
    string cur_sub;
    const std::set<int> drop_sw = drop_switches(src);

    // VPW's SAM processor gates switch 63 on two legacy solenoids; SPIKE 2 reads ball
    // presence from its magnet sensor directly
    int sensors = 0;
    src = sw63_handlers(src, sensors);
    if (sensors != 2) {
        err = "the script is not the one this patcher knows: missing magnet sensor handlers";
        return false;
    }

    static const std::regex re_sub(R"(^(?:public |private )?sub\s+([A-Za-z0-9_]+))", RI);
    static const std::regex re_gamename(R"x(^const cgamename\s*=\s*"mtl_180h")x");
    static const std::regex re_usesol(R"(^const usesolenoids\s*=)");
    static const std::regex re_uselamps(R"(^const uselamps\s*=)");
    static const std::regex re_modsol(R"(^const usevpmmodsol\s*=)");
    static const std::regex re_exit(R"(^sub\s+table1?_exit\b)");
    static const std::regex re_stop(R"(\bController\.Stop\b)", RI);
    static const std::regex re_tilt(R"(^vpmnudge\.tiltswitch\s*=)");
    static const std::regex re_start(R"(^if keycode = startgamekey then controller\.switch\(16\))");
    static const std::regex re_vpmkey(R"(^if vpmkey(down|up)\(keycode\))");
    static const std::regex re_flip(R"x(^solcallback\((15|16)\)\s*=\s*("[^"]*")(.*)$)x", RI);
    static const std::regex re_coffinproc(R"x(^solcallback\((?:57|58)\)\s*=\s*"updatecoffinprocessorboard\b)x");
    static const std::regex re_hole(R"(^magnethole\.isdropped\s*=)");
    static const std::regex re_drop(R"(^(\s*controller\.switch\(switchid\s+mod\s+100\)\s*=\s*)([01])(\s*(?:'.*)?)$)", RI);
    static const std::regex re_lit(R"(^(\s*controller\.switch\(\s*)(\d+)(\s*\)\s*=\s*)([01])(\s*(?:'.*)?)$)", RI);

    for (const string& raw : split(src)) {
        string line = rstrip_cr(raw);
        const string s = strip(line), low = lower(s);
        std::smatch msub;
        const bool is_sub = match(s, re_sub, &msub);
        if (is_sub) cur_sub = lower(msub[1].str());
        if (low == "end sub") cur_sub.clear();
        std::smatch mm;

        // ---- the header: our system script, our title, our conventions
        if (starts(low, "executeglobal gettextfile(\"controller.vbs\")")) {
            out.push_back("ExecuteGlobal GetTextFile(\"UnSpike.vbs\")");
            seen.insert("system");
            continue;
        }
        if (starts(low, "if err then msgbox \"can't open controller.vbs\"")) {
            out.push_back("If Err Then MsgBox \"You need UnSpike.vbs beside this table (UnSpike's vpx folder)\"");
            continue;
        }
        if (match(low, re_gamename)) {
            out.push_back("Const cGameName = \"" + m["title"].str + "\"\t' UnSpike: SPIKE 2 Metallica Remastered (was mtl_180h)");
            out.push_back("PadB2SName = \"mtl_180h\"\t' UnSpike: the backglass (B2S, DOF) knows the table by its ROM");
            seen.insert("gamename");
            continue;
        }
        if (match(low, re_usesol)) {
            out.push_back("Const UseSolenoids = 2\t' UnSpike: fast flips on the controller's game-on solenoid");
            seen.insert("usesol");
            continue;
        }
        if (match(low, re_uselamps)) {
            out.push_back("Const UseLamps = 0\t' UnSpike: PadUpdateLamps (LampCallback) reads ChangedLamps itself");
            seen.insert("uselamps");
            continue;
        }
        if (match(low, re_modsol)) {
            out.push_back("Const UseVPMModSol = 0\t' UnSpike: the controller reports solenoids 0/1");
            seen.insert("modsol");
            continue;
        }
        if (match(low, re_exit) && has(low, "controller.stop")) {  // the backglass UnSpike.vbs started goes with the table
            out.push_back(std::regex_replace(line, re_stop, "Controller.Stop : PadStopB2S", std::regex_constants::format_first_only));
            continue;
        }
        if (starts(low, "loadvpm ")) {
            out.push_back("' UnSpike: this title's cabinet (UnSpike.vbs defaults to godzilla_le's)");
            out.push_back(fmt("swLRFlip = %d : swLLFlip = %d : swULFlip = 0 : swURFlip = 0", cab["right_flipper"].i(), cab["left_flipper"].i()));
            out.push_back("LoadVPM \"01000000\", \"UnSpike.vbs\", 3.10");
            seen.insert("loadvpm");
            continue;
        }

        // ---- Table_Init
        if (cur_sub == "table_init" && low == "initvpmfflipssam") {
            out.push_back("\t' UnSpike: no SAM fast-flip class; core.vbs flips on GameOnSolenoid (UseSolenoids 2)");
            seen.insert("fflips");
            continue;
        }
        if (cur_sub == "table_init" && starts(low, "vpmmaplights alllamps")) {
            out.push_back(line);
            out.push_back("\tPadLampsInit");
            out.push_back("\tSet LampCallback = GetRef(\"PadUpdateLamps\")");
            for (auto& gi : m["gi_on"]["lights"].arr) out.push_back("\t" + gi.str + ".State = 1\t' UnSpike: white GI on (no GI LED on SPIKE 2)");
            seen.insert("lamps");
            continue;
        }
        if (cur_sub == "table_init" && match(low, re_tilt)) {
            out.push_back("\tvpmNudge.TiltSwitch = swTilt\t' UnSpike: Tilt Pendulum");
            seen.insert("tilt");
            continue;
        }

        // ---- keys: Start is UnSpike.vbs's; the lockbar is the Action button
        const bool keysub = cur_sub == "table_keydown" || cur_sub == "table_keyup";
        if (keysub && match(low, re_start)) {
            out.push_back("\t' UnSpike: Start is pressed by UnSpike.vbs's vpmKeyDown/vpmKeyUp");
            seen.insert("start_" + cur_sub);
            continue;
        }
        if (keysub && match(low, re_vpmkey)) {
            out.push_back(fmt("\tIf keycode = LockBarKey Then Controller.Switch(%d) = %d\t' UnSpike: Action button", cab["launch"].i(),
                              cur_sub == "table_keydown" ? 1 : 0));
            out.push_back(line);
            seen.insert("lockbar_" + cur_sub);
            continue;
        }

        // ---- flipper callbacks on core.vbs's Consts
        if (match(s, re_flip, &mm)) {
            const bool left = mm[1].str() == "15";
            out.push_back(string("SolCallback(") + (left ? "sLLFlipper" : "sLRFlipper") + ") = " + mm[2].str() + mm[3].str() +
                          "\t' UnSpike: SPIKE 2 " + (left ? "LEFT" : "RIGHT") + " FLIPPER");
            seen.insert("flip" + mm[1].str());
            continue;
        }
        if (match(low, re_coffinproc)) continue;  // SAM-only magnet processor; the sensor handlers report ball presence

        if (is_sub && cur_sub == "coffinmagdown") {
            out.push_back(line);
            out.push_back("\tPadCoffinDown = CBool(Enabled)");
            out.push_back("\tPadUpdateMagnetPower");
            seen.insert("coffin_down");
            continue;
        }
        if (cur_sub == "hammer" && match(low, re_hole)) {  // the hammer's short pulse ends before the disappearing-ball coil is released
            seen.insert("hammer_hole");
            continue;
        }

        // ---- the drop-bank helpers used SAM's inverse polarity; the controller's Switch
        // is logical: a dropped target makes its switch
        if (match(line, re_drop, &mm)) {
            out.push_back(mm[1].str() + std::to_string(1 - atoi(mm[2].str().c_str())) +
                          "\t' UnSpike: dropped closes, raised opens the Spike switch");
            continue;
        }
        if (starts(low, "' this table has raised dt switches = 1")) {
            out.push_back("' UnSpike: the Spike switch is logical: raised DT switches = 0 and dropped = 1");
            continue;
        }
        if (match(line, re_lit, &mm) && mm[2].length() < 7 && drop_sw.count(atoi(mm[2].str().c_str())))
            line = mm[1].str() + mm[2].str() + mm[3].str() + std::to_string(1 - atoi(mm[4].str().c_str())) +
                   "\t' UnSpike: raised opens the Spike switch";

        // ---- literal switch numbers
        line = sub_fn(line, sw_re, [&](const std::smatch& w) {
            const string d = w[2].str();
            const int n = d.size() > 6 ? 1000000 : atoi(d.c_str());
            if (n >= 1000) return w[0].str();
            auto f = rewrite.find(n);
            if (f == rewrite.end() || !f->second) {
                dropped++;
                return w[0].str();  // left on its SAM number: the controller drops it
            }
            rewritten++;
            return w[1].str() + std::to_string(1000 + f->second);
        });
        out.push_back(line);
    }

    std::set<string> missing;
    for (const char* w : {"system", "gamename", "usesol", "uselamps", "modsol", "loadvpm", "fflips", "lamps", "tilt",
                          "start_table_keydown", "start_table_keyup", "lockbar_table_keydown", "lockbar_table_keyup", "flip15",
                          "flip16", "coffin_down", "hammer_hole"})
        if (!seen.count(w)) missing.insert(w);
    if (!missing.empty()) {
        err = "the script is not the one this patcher knows: no " + join(Strs(missing.begin(), missing.end()), ", ");
        return false;
    }
    Strs tail = {""};
    append(tail, gen_lamp_block(m));
    append(tail, gen_magnet_timer(m));
    append(tail, gen_test_timer());
    tail.push_back("");
    text = join(out, "\n") + join(tail, "\n");
    rep.push_back(fmt("literal switch numbers rewritten: %d; left on SAM numbers (no SPIKE 2 switch): %d", rewritten, dropped));
    return true;
}

bool retrofit_items(const Table& t, const json::Value& m, std::vector<Bytes>& items, string& err) {
    std::map<string, std::pair<string, const Bytes*>> by_name;
    for (auto& d : t.items) {
        const ItemInfo ii = item_info(d);
        by_name[ii.name] = {ii.kind, &d};
    }
    for (auto& [name, v] : m["retrofit_timers"].obj) {
        if (name == "_") continue;
        if (by_name.count(name)) {
            err = "the table already has an object named " + name;
            return false;
        }
        auto it = by_name.find(v["clone"].str);
        if (it == by_name.end() || it->second.first != "Timer") {
            err = "the table has no Timer named " + v["clone"].str;
            return false;
        }
        Bytes item = set_fields(clone_item(*it->second.second, name, 0, 0), {{"TMON", i32(1)}, {"TMIN", i32(v["interval_ms"].i())}}, err);
        if (item.empty()) return false;
        items.push_back(item);
    }
    return true;
}

}  // namespace

bool patch_metallica(const Table& t, const json::Value& m, Patched& out, std::string& err) {
    string text;
    if (!patch_script(t.script(), m, text, out.report, err)) return false;
    out.script = mute_music(batch_table_script(text), out.report);
    out.streams = mute_sounds(t, m, out.report);
    return retrofit_items(t, m, out.items, err);
}

}  // namespace unspike::vpx
