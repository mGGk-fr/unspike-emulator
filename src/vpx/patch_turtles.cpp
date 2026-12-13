// patch_turtles.cpp - a C++ port of spike2-vpx's patch_turtles_le.py (MIT, (c) D.
// Vanderburgh, A. J. Bergh), for UnSpike: Bigus / Cheese3075's "Teenage Mutant
// Ninja Turtles (Stern-Data East mash-up)" v2.86d, rewired from Data East's 1991
// tmnt_104 ROM to the SPIKE 2 game running turtles_pro (turtles_pro.vpxmap.json)
// or turtles_le (turtles_le.vpxmap.json, the same table renumbered for the LE).
//
// The body is Stern's TMNT LE (the Party Wagon van with its lock, one right
// spinner); the brain was Data East's. WHAT CHANGES, all of it driven by the map:
//
//   script   controller.vbs + DE.VBS -> UnSpike.vbs (UnSpike.Controller), the
//            cabinet switches set to the title's ids;
//            every switch edge -> its SPIKE 2 id + 1000, by the object whose
//            event sub sends it (Data East shared numbers between objects);
//            the solenoid block -> the SPIKE 2 coils;
//            the table's own kicker trough -> a cvpmBallStack on TROUGH 1..6 +
//            JAM with the machine's six balls, emptied by the TROUGH coil;
//            the van kicker -> the lock's two sections: a ball goes into the
//            UPPER one (UPPER LOCK 1..3), the UPPER LOCK coil drops it into the
//            lower one (LOWER LOCK, a cvpmBallStack), the LOWER LOCK coil lets
//            it out; a ball rolling down the LAIR lane (lair_lane) stops on a
//            post there, LOWER LOCK 1, and rolls on on that coil; KRANG shakes
//            Krang;
//            UpdateLamps' inserts -> their Stern LEDs, the flasher domes
//            LampFlasher drives -> the Stern flash LEDs; GI follows the GI LEDs,
//            the pizza turntable the SPIN DISC outputs (LE) or the PIZZA MOTOR
//            coil (Pro); the lamp arrays grow to 3000;
//            slingshots, the left ramp entry, the van entry and the right ramp
//            exit send the edges the Data East script never did;
//            the Lockbar key holds the Action button (launch); the Plunger key
//            is the table's own plunger;
//            the shooter lane's upper switch on a trigger of its own;
//            closing the table stops the game, its backglass and DOF.
//   objects  the retrofit inserts (the turtle faces on the plaque), the upper
//            shooter lane trigger, the LAIR post and PadTestTimer.
//   sounds   as patch_godzilla (vpxsounds.py).
//
// Everything else - art, physics, ramps, sounds, animations - is the authors'.
#include <set>

#include "inflate.h"
#include "patch_rom.h"
#include "textutil.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace unspike::vpx {
namespace {

using namespace txt;
constexpr int LAMP_ARRAY = 3000;      // lamp numbers run to 1000 + 15 * 100 + 95
constexpr int VAN_ROLL_MS = 240;      // a ball's roll from the upper section's post down to LOWER LOCK
constexpr int VAN_CROSS_MS = 80;      // a ball shot into the upper section crosses each free switch above its place
constexpr int HEAL_MS = 1000;         // a lock step this overdue was lost from vpmTimer's queue
constexpr int LAIR_ARM_MS = 2000;     // how long the LAIR post waits, armed, for a ball going down

const char* const PLUNGER_MARK = "' UnSpike: the plunger key is the table's own plunger, the lockbar key the Action button (launch)";
const char* const EXIT_MARK = "' UnSpike: closing the table stops the game, its backglass and DOF";
// the lines a patched script carries once it has each feature (patch_turtles_le.py's marks)
const char* const FACE_MARK = "' UnSpike: each turtle's square on the sign lights from its own LED";
const char* const RAMP_MARK = "' UnSpike: the ramp signs light their Training and Glider panels while the game plays";
const char* const DOME_MARK = "' UnSpike: the ramp signs' clear domes flash for Training";
const char* const PIZZA_MAG_MARK = "' UnSpike: the pizza disc's magnet holds balls while the game holds PIZZA MAGNET";
const char* const UP_FLIP_MARK = "' UnSpike: the upper left flipper follows its own coil, which the game can hold up by itself";
const char* const HEAL_TICK_MARK = "' UnSpike: a lock step the timer queue lost is taken within a second, not at the next lock coil";
const char* const ORBIT_MARK = "' UnSpike: the flashers on each orbit follow that orbit's own flash LED";
// TURTLE MICHEALANGELO..LEONARDO (8/59..62), LEFT / RIGHT RAMP TRAINING (9/49, 9/62)
const std::set<int> TURTLE_LAMPS = {1859, 1860, 1861, 1862}, TRAINING_LAMPS = {1949, 1962};
// cvpmMagnet's strength, GrabCenter off: catches a ball rolling onto the disc slow or fast and holds
// two or three there side by side (PAD-1950, headless VPX physics on this table)
constexpr int PIZZA_MAG_STRENGTH = 25;

bool note(const string& k) { return !k.empty() && k[0] == '_'; }
int lamp_num(const json::Value& led) { return 1000 + led[0].i() * 100 + led[1].i(); }

std::vector<int> sw_holds(const json::Value& m, const char* key) {  // a 0 in the map (no such switch) is left out
    std::vector<int> out;
    for (auto& x : m["switch_holds"][key].arr)
        if (x.i()) out.push_back(1000 + x.i());
    return out;
}
string join_ints(const std::vector<int>& v, const char* sep) {
    Strs s;
    for (int x : v) s.push_back(std::to_string(x));
    return join(s, sep);
}

string object_of(const string& sub) {  // `sw20a_unHit` -> sw20a
    const size_t u = sub.rfind('_');
    return u == string::npos ? sub : sub.substr(0, u);
}

Strs cabinet_lines(const json::Value& m) {
    const auto& c = m["cabinet"];
    return {
        "' ---- UnSpike: turtles_le's cabinet (switch_list.txt ids + 1000); UnSpike.vbs",
        "' ---- carries godzilla_le's, so the ones that differ are set here",
        fmt("swStartButton = %d : swTilt = %d : swSlamTilt = %d", c["start"].i(), c["tilt"].i(), c["slam"].i()),
        fmt("swLaunch = %d", c["launch"].i()),
        fmt("swLLFlip = %d : swLRFlip = %d : swULFlip = %d", c["left_flipper"].i(), c["right_flipper"].i(), c["up_left_flipper"].i()),
        "swCoin1 = 1039 : swCoin2 = 1040 : swCoin3 = 1041",
    };
}

Strs gen_sol_callbacks(const json::Value& m) {
    Strs out = {"'---- UnSpike: SPIKE 2 coils, numbered as turtles_le.vpxmap.json `solenoids` says"};
    for (auto& [num, s] : m["solenoids"].obj) {
        if (num == "_" || !truthy(s.get("callback"))) continue;
        const string& name = s["callback"].str;
        const string c = name == "SolRFlipper" ? "sLRFlipper" : name == "SolLFlipper" ? "sLLFlipper" : name == "SolULFlipper" ? "sULFlipper" : num;
        out.push_back(fmt("SolCallback(%s) = \"%s\"          ' %s", c.c_str(), name.c_str(), s["name"].str.c_str()));
    }
    return out;
}

Strs gen_lamp_lines(const json::Value& m) {
    std::vector<std::pair<int, std::vector<std::pair<string, string>>>> by_num;  // in first-seen order
    auto add = [&](int num, const string& light, const string& name) {
        for (auto& e : by_num)
            if (e.first == num) { e.second.push_back({light, name}); return; }
        by_num.push_back({num, {{light, name}}});
    };
    for (auto& [light, v] : m["lamps"].obj)
        if (light != "_") add(lamp_num(v["leds"][0]), light, v["name"].str);
    for (auto& [light, v] : m["retrofit_lights"]["lights"].obj) add(lamp_num(v["leds"][0]), light, "retrofit");
    Strs out = {"\t'---- UnSpike: every insert on its SPIKE 2 LED (1000 + node * 100 + index)"};
    for (auto& [num, lights] : by_num) {
        for (size_t k = 1; k < lights.size(); k++)
            out.push_back(fmt("\tNFadeLm %d, %s    ' %s", num, lights[k].first.c_str(), lights[k].second.c_str()));
        out.push_back(fmt("\tNFadeL %d, %s    ' %s", num, lights[0].first.c_str(), lights[0].second.c_str()));
    }
    // PAD-1914: a sign's panel glows while its LED is lit
    for (auto& [name, v] : m["lit_overlays"].obj)
        if (!note(name)) out.push_back(fmt("\tPadLitOverlay %d, %s    ' %s", lamp_num(v["leds"][0]), name.c_str(), v["name"].str.c_str()));
    out.push_back("\tPadGiTick");
    out.push_back(string("\tPadVanHeal        ") + HEAL_TICK_MARK);
    if (m.get("disc_leds")) out.push_back("\tPadDiscTick");
    return out;
}

// A retrofit trigger with a `switch` holds that switch while a ball sits on it.
Strs trigger_subs(const json::Value& m) {
    Strs out;
    for (auto& [name, v] : m["retrofit_triggers"].obj) {
        if (note(name) || !truthy(v.get("switch"))) continue;
        const int sid = 1000 + v["switch"].i();
        out.push_back("' " + name + ": " + (v.get("why") ? py(v["why"]) : ""));
        out.push_back(fmt("Sub %s_Hit : Controller.Switch(%d) = 1 : End Sub", name.c_str(), sid));
        out.push_back(fmt("Sub %s_unHit : Controller.Switch(%d) = 0 : End Sub", name.c_str(), sid));
        out.push_back("");
    }
    return out;
}

// The pizza disc: the LE's SPIN DISC CW / CCW LED outputs, or the Pro's PIZZA MOTOR coil
// (commanded again every ~2.25 s while it turns, so it spins until no command came for 3 s).
Strs disc_subs(const json::Value& m) {
    if (!m.get("disc_leds"))
        return {"' the pizza disc: the PIZZA MOTOR coil, commanded again and again while it turns",
                "Sub PadPizzaMotor(Enabled)",
                "\tIf Enabled Then",
                "\t\tpadDiscOn = padDiscOn + 1",
                "\t\tIf padDiscOn = 1 Then SolPizzaSpin True",
                "\t\tvpmTimer.AddTimer 3000, \"PadPizzaQuiet \" & padDiscOn & \" '\"",
                "\tEnd If",
                "End Sub",
                "",
                "Sub PadPizzaQuiet(n)",
                "\tIf n = padDiscOn Then",
                "\t\tpadDiscOn = 0",
                "\t\tSolPizzaSpin False",
                "\tEnd If",
                "End Sub",
                ""};
    const int cw = lamp_num(m["disc_leds"]["cw"]), ccw = lamp_num(m["disc_leds"]["ccw"]);
    return {fmt("' the pizza disc: SPIN DISC CW (%d) / CCW (%d) are the motor's outputs", cw, ccw),
            "Sub PadDiscTick",
            "\tDim lit",
            "\tlit = 0",
            fmt("\tIf LampState(%d) Or LampState(%d) Then", cw, ccw),
            "\t\tlit = 1",
            "\tEnd If",
            "\tIf lit <> padDiscOn Then",
            "\t\tpadDiscOn = lit",
            fmt("\t\tttPizza.SpinCW = (LampState(%d) = 0)", ccw),
            "\t\tSolPizzaSpin (lit = 1)",
            "\tEnd If",
            "End Sub",
            ""};
}

// PadVanRollIn(place): a ball shot in crosses the free switches above `place` and rests on it.
Strs roll_in_sub(const std::vector<int>& up) {
    Strs lines = {"Sub PadVanRollIn(place)", "\tSelect Case place"};
    for (size_t place = 1; place <= up.size(); place++) {
        lines.push_back(fmt("\tCase %zu", place));
        int t = 0;
        for (size_t k = up.size(); k-- > place;) {
            lines.push_back(fmt("\t\tvpmTimer.AddTimer %d, \"Controller.Switch(%d) = 1 '\"", t, up[k]));
            lines.push_back(fmt("\t\tvpmTimer.AddTimer %d, \"Controller.Switch(%d) = 0 '\"", t + VAN_CROSS_MS / 2, up[k]));
            t += VAN_CROSS_MS;
        }
        lines.push_back(fmt("\t\tvpmTimer.AddTimer %d, \"PadVanRest '\"", t + VAN_CROSS_MS / 2));
    }
    append(lines, {"\tEnd Select", "End Sub", ""});
    return lines;
}

// bsVan's InitKick arguments: the map's van_exit kicker (the Pro lets its lock balls out at the top
// of the left orbit, PAD-1952), else the van's own sw41
string van_exit_kick(const json::Value& m) {
    const auto& v = m["van_exit"];
    if (!truthy(&v)) return "sw41, 190, 7";
    return fmt("%s, %d, %d   ' UnSpike: out at the top of the left orbit", v["name"].str.c_str(), v["kick"][0].i(), v["kick"][1].i());
}

// the table's upper left flipper object, when its coil (36) has a callback
string up_flipper(const json::Value& m) {
    const json::Value* s = m["solenoids"].get("36");
    return s && s->type == json::Value::Object && (*s)["callback"].str == "SolULFlipper" && s->get("flipper") ? (*s)["flipper"].str : "";
}

// SolULFlipper: the upper left flipper on its own coil, SolCallback(36) (sULFlipper), which
// core.vbs's vpmFlips wraps as it does the other two
Strs up_flipper_subs(const json::Value& m) {
    const string f = up_flipper(m);
    if (f.empty()) return {};
    return {UP_FLIP_MARK,
            "Sub SolULFlipper(Enabled)",
            "\tIf Enabled Then",
            "\t\tPlaySoundAt \"fx_Flipperup\", " + f + " : " + f + ".RotateToEnd",
            "\tElse",
            "\t\tPlaySoundAt \"fx_Flipperdown\", " + f + " : " + f + ".RotateToStart",
            "\tEnd If",
            "End Sub",
            ""};
}

// the solenoid whose callback is the pizza disc's magnet, or -1
int pizza_magnet_sol(const json::Value& m) {
    for (auto& [num, s] : m["solenoids"].obj)
        if (num != "_" && s.type == json::Value::Object && s["callback"].str == "PadPizzaMagnet") return atoi(num.c_str());
    return -1;
}

// PizzaTrigger feeds the turntable and the magnet both. While the magnet is on, the balls on the
// disc are the magnet's alone: core.vbs's turntable throws every ball off a magnet that does not
// snap it to the centre (PAD-1950)
Strs pizza_magnet_subs(const json::Value& m) {
    if (pizza_magnet_sol(m) < 0) return {};
    return {PIZZA_MAG_MARK,
            "Sub PizzaTrigger_Hit",
            "\tpadPizzaMag.AddBall ActiveBall",
            "\tIf Not padPizzaMag.MagnetOn Then ttPizza.AddBall ActiveBall",
            "End Sub",
            "Sub PizzaTrigger_UnHit",
            "\tttPizza.RemoveBall ActiveBall",
            "\tpadPizzaMag.RemoveBall ActiveBall",
            "End Sub",
            "' the PIZZA MAGNET coil: the balls on the disc stay put while it holds, and",
            "' the spinning disc throws them off again once it lets go",
            "Sub PadPizzaMagnet(Enabled)",
            "\tDim b",
            "\tpadPizzaMag.MagnetOn = Enabled",
            "\tFor Each b In padPizzaMag.Balls",
            "\t\tIf Enabled Then ttPizza.RemoveBall b Else ttPizza.AddBall b",
            "\tNext",
            "End Sub",
            ""};
}

// LampFlasher's closing blocks: each moved object's on and off lines under its own LED
// (lamp_flasher_objects, PAD-1963)
struct Moved { Strs on, off; };
Strs moved_flasher_lines(const std::map<int, Moved>& moved) {
    Strs out;
    if (!moved.empty()) out.push_back(ORBIT_MARK);
    for (auto& [lamp, mv] : moved) {
        out.push_back(fmt("If LampState(%d) = 1 Then", lamp));
        for (auto& l : mv.on) out.push_back("\t" + l);
        if (!mv.off.empty()) {
            out.push_back("Else");
            for (auto& l : mv.off) out.push_back("\t" + l);
        }
        out.push_back("End If");
    }
    return out;
}

string lair_post_name(const json::Value& m) {
    const auto& lane = m["lair_lane"];
    return truthy(lane.get("trigger")) && lane["post"].get("name") ? lane["post"]["name"].str : "";
}

// The Pro's LAIR lane: a ball rolling down it arms the post below the switch; the post holds
// it on LOWER LOCK 1 and lets it go on the LOWER LOCK coil.
Strs lair_subs(const json::Value& m, const std::vector<int>& van) {
    const string post = lair_post_name(m);
    if (post.empty()) return {};
    const int n = int(van.size());
    const char* p = post.c_str();
    return {"' the LAIR lane: a ball rolling down it (in under the upper flipper) arms the post below the switch",
            "Sub PadLairIn(aTrigger)",
            fmt("\tIf ActiveBall.VelY > 0 And Not padLairHeld And bsVan.Balls + padVanFalling < %d Then", n),
            fmt("\t\t%s.Enabled = True", p),
            "\t\tpadLairArmT = GameTime",
            fmt("\t\tvpmTimer.AddTimer %d, \"PadLairDisarm '\"", LAIR_ARM_MS),
            "\tEnd If",
            "End Sub",
            "",
            "Sub PadLairDisarm",
            fmt("\tIf Not padLairHeld Then %s.Enabled = False", p),
            "End Sub",
            "",
            "' the LOWER LOCK post holds the LAIR ball on LOWER LOCK 1",
            fmt("Sub %s_Hit", p),
            fmt("\tIf padLairHeld Or bsVan.Balls + padVanFalling >= %d Then", n),
            fmt("\t\t%s.Kick 180, 3        ' the place filled meanwhile: on through", p),
            fmt("\t\t%s.Enabled = False", p),
            "\t\tExit Sub",
            "\tEnd If",
            "\tpadLairHeld = True",
            "\tbsVan.Balls = bsVan.Balls + 1",
            "\tbsVan.Update",
            "End Sub",
            "",
            "' LOWER LOCK with the LAIR ball on LOWER LOCK 1: the post drops, it rolls on to the left flipper",
            "Sub PadLairOut",
            "\tpadLairHeld = False",
            "\tbsVan.Balls = bsVan.Balls - 1",
            "\tbsVan.Update",
            fmt("\t%s.Kick 180, 3", p),
            fmt("\t%s.Enabled = False", p),
            "End Sub",
            ""};
}

// PAD-2027: a glider table patched before the machine steered and centred its glider is patched again
const char* const GLIDER_MARK =
    "' UnSpike: the glider follows the machine's servo, centre too, and reports its ball on GLIDER LOCK OPTO";

// PAD-2027 (patch_turtles_le.py's glider_subs): Msaint30's glider on this table (its GL_ ramps,
// GL_Diverter and GL_SetDiverter, kept from the author's table by the merge) steered by the machine. The
// ball on the deck closes GLIDER LOCK OPTO; the game then turns GLIDER DIVERTER SERVO, read as a
// lamp (raw_coil_rewrite): low levels point left, high ones right, the middle is centred. The table's
// own GL_Timer, which caught and steered the ball by itself, is switched off. Its newer
// GL_SetDiverter only turns left or right, so a centred servo centres the diverter and models
// directly, and the table's own diverter angles are put back before the next left or right turn.
// A table without that glider leaves the timer off and nothing else.
Strs glider_subs(const json::Value& g) {
    const int x0 = g["deck"]["x"][0].i(), x1 = g["deck"]["x"][1].i(), y0 = g["deck"]["y"][0].i(), y1 = g["deck"]["y"][1].i();
    const int z = g["deck"]["z_above"].i();
    const json::Value* cv = g.get("centre");
    const string angle = cv && truthy(cv) ? py((*cv)["angle"]) : "4", model = cv && truthy(cv) ? py((*cv)["model"]) : "4";
    const int left = g["left_at_most"].i(), right = g["right_at_least"].i(), hold = g["hold_ms"].i();
    return {"",
            GLIDER_MARK,
            "' A ball on the glider's deck closes GLIDER LOCK OPTO. The game then turns the",
            fmt("' GLIDER DIVERTER SERVO (its drive level: %d and below points left, %d and above", left, right),
            "' right, centred between). While it is centred the ball waits at the top of the",
            fmt("' deck, %d ms at most, then rolls off to the left as the table's own glider let it.", hold),
            "Dim padGliderOn, padGlider91, padGliderLvl, padGliderDir, padGliderT0, padGliderHeld",
            "Dim padGliderA0, padGliderA1",
            "padGliderOn = -1 : padGlider91 = False : padGliderLvl = -1 : padGliderDir = 0 : padGliderT0 = 0",
            "Set padGliderHeld = CreateObject(\"Scripting.Dictionary\")",
            "Sub PadGliderStart",
            "\tpadGliderOn = 0",
            "\tOn Error Resume Next",
            "\tGL_Timer.Enabled = False",
            "\tpadGliderA0 = GL_Diverter.StartAngle : padGliderA1 = GL_Diverter.EndAngle",
            "\tErr.Clear",
            "\tGL_SetDiverter 1",
            "\tIf Err.Number = 0 Then padGliderOn = 1",
            "\tOn Error GoTo 0",
            "\tIf padGliderOn = 1 Then PadGliderSteer 0",
            "\tIf padGliderOn = 0 Then PadGliderTimer.Enabled = False",
            "End Sub",
            "Sub PadGliderSteer(dir)",
            "\tpadGliderDir = dir",
            "\tOn Error Resume Next",
            "\tIf dir = 0 Then",
            "\t\tGL_Diverter.StartAngle = " + angle + " : GL_Diverter.EndAngle = " + angle + " : GL_Diverter.RotateToEnd",
            "\t\tGL_primGlider.RotY = " + model + " : GL_primGlider2.RotY = " + model,
            "\tElse",
            "\t\tIf Not IsEmpty(padGliderA0) Then GL_Diverter.StartAngle = padGliderA0 : GL_Diverter.EndAngle = padGliderA1",
            "\t\tGL_SetDiverter dir",
            "\tEnd If",
            "\tOn Error GoTo 0",
            "\tIf dir <> 0 Then padGliderHeld.RemoveAll",
            "End Sub",
            "Sub PadGliderTimer_Timer",
            "\tDim b, on91, k, p, lvl",
            "\tIf padGliderOn = -1 Then PadGliderStart",
            "\tIf padGliderOn = 0 Then Exit Sub",
            fmt("\tlvl = LampState(%d)", g["servo"].i()),
            "\tIf lvl <> padGliderLvl Then",
            "\t\tpadGliderLvl = lvl",
            fmt("\t\tIf lvl > 0 And lvl <= %d Then", left),
            "\t\t\tPadGliderSteer 1",
            fmt("\t\tElseIf lvl >= %d Then", right),
            "\t\t\tPadGliderSteer -1",
            "\t\tElseIf lvl > 0 Then",
            "\t\t\tPadGliderSteer 0",
            "\t\tEnd If",
            "\tEnd If",
            "\ton91 = False",
            "\tFor Each b In GetBalls",
            fmt("\t\tIf b.Z > %d And b.X > %d And b.X < %d And b.Y > %d And b.Y < %d Then", z, x0, x1, y0, y1),
            "\t\t\ton91 = True",
            "\t\t\tIf Not padGlider91 And padGliderHeld.Count = 0 Then padGliderT0 = GameTime",
            "\t\t\tk = CStr(b.ID)",
            fmt("\t\t\tIf padGliderDir = 0 And (b.Y < %d Or padGliderHeld.Exists(k)) Then", g["hold_above_y"].i()),
            fmt("\t\t\t\tIf GameTime - padGliderT0 < %d Then", hold),
            "\t\t\t\t\tIf Not padGliderHeld.Exists(k) Then padGliderHeld.Add k, Array(b.X, b.Y, b.Z)",
            "\t\t\t\t\tp = padGliderHeld(k)",
            "\t\t\t\t\tb.X = p(0) : b.Y = p(1) : b.Z = p(2)",
            "\t\t\t\t\tb.VelX = 0 : b.VelY = 0 : b.VelZ = 0",
            "\t\t\t\tElse",
            "\t\t\t\t\tPadGliderSteer 1",
            "\t\t\t\tEnd If",
            "\t\t\tEnd If",
            "\t\tEnd If",
            "\tNext",
            "\tIf on91 <> padGlider91 Then",
            "\t\tpadGlider91 = on91",
            fmt("\t\tController.Switch(%d) = on91", 1000 + g["opto"].i()),
            "\t\tIf Not on91 Then",
            "\t\t\tpadGliderHeld.RemoveAll",
            "\t\t\tpadGliderLvl = -1        ' the deck is empty: back to where the servo points",
            "\t\tEnd If",
            "\tEnd If",
            "End Sub"};
}

Strs pad_subs(const json::Value& m) {
    Strs gi;
    for (auto& l : m["gi_leds"]["leds"].arr) gi.push_back(fmt("LampState(%d)", lamp_num(l)));
    const std::vector<int> van = sw_holds(m, "van"), up = sw_holds(m, "van_upper");
    Strs up_sw;
    for (size_t k = 0; k < up.size(); k++)
        append(up_sw, {fmt("\tIf padVanUp >= %zu Then", k + 1), fmt("\t\tController.Switch(%d) = 1", up[k]), "\tElse",
                       fmt("\t\tController.Switch(%d) = 0", up[k]), "\tEnd If"});
    std::set<int> flash;
    for (auto& [k, v] : m["lamp_flasher_numbers"].obj)
        if (!note(k)) flash.insert(v.i());
    auto has_all = [&](const std::set<int>& want) { return std::includes(flash.begin(), flash.end(), want.begin(), want.end()); };
    Strs overlays;
    for (auto& [k, v] : m["lit_overlays"].obj)
        if (!note(k)) overlays.push_back(k);
    Strs out = {"", "'---- UnSpike: what the SPIKE 2 machine drives that Data East's ROM did not ----"};
    if (has_all(TURTLE_LAMPS)) out.push_back(FACE_MARK);
    if (std::any_of(overlays.begin(), overlays.end(), [](const string& k) { return starts(k, "PadSign"); })) out.push_back(RAMP_MARK);
    if (has_all(TRAINING_LAMPS)) out.push_back(DOME_MARK);
    if (!overlays.empty())
        append(out, {"' a lit panel of a sign (PAD-1914): shown while its LED is lit, hidden",
                     "' when it goes out; set only when that changes",
                     "Dim padOverlayLit : Set padOverlayLit = CreateObject(\"Scripting.Dictionary\")",
                     "Sub PadLitOverlay(nr, obj)",
                     "\tDim lit",
                     "\tlit = (LampState(nr) <> 0)",
                     "\tIf padOverlayLit.Exists(obj.Name) Then",
                     "\t\tIf padOverlayLit(obj.Name) = lit Then Exit Sub",
                     "\tElseIf Not lit Then",
                     "\t\tExit Sub",
                     "\tEnd If",
                     "\tpadOverlayLit(obj.Name) = lit",
                     "\tobj.Visible = lit",
                     "End Sub",
                     ""});
    append(out, {"' GI: the machine's GI LEDs; SolGi(True) puts the table's GI OUT",
                 "Sub PadGiTick",
                 "\tDim lit",
                 "\tlit = 0",
                 "\tIf " + join(gi, " Or ") + " Then",
                 "\t\tlit = 1",
                 "\tEnd If",
                 "\tIf lit <> padGiState Then",
                 "\t\tpadGiState = lit",
                 "\t\tSolGi (lit = 0)",
                 "\tEnd If",
                 "End Sub",
                 ""});
    append(out, up_flipper_subs(m));
    append(out, pizza_magnet_subs(m));
    append(out, disc_subs(m));
    append(out, {fmt("' the lock's upper section (UPPER LOCK 1..%zu): a ball shot in rests on the", up.size()),
                 "' UPPER LOCK post. The game counts a lock there; a ball put straight into",
                 "' the lower section was let out again at once. On its way down",
                 "' it rolls over the free switches above its place, as on the machine: the",
                 "' game calls a lock switch that no ball crosses for many balls broken, and",
                 "' then lights no more locks",
                 "Sub PadVanIn(aKicker)",
                 fmt("\tIf padVanUp + padVanComing < %zu Then", up.size()),
                 "\t\taKicker.DestroyBall",
                 "\t\tpadVanComing = padVanComing + 1",
                 "\t\tpadVanComeT = GameTime",
                 "\t\tPadVanRollIn padVanUp + padVanComing",
                 "\tElse",
                 "\t\taKicker.Kick 190, 7        ' the upper section is full: it comes back out",
                 "\tEnd If",
                 "End Sub",
                 ""});
    append(out, roll_in_sub(up));
    append(out, {"Sub PadVanRest",
                 "\tIf padVanComing <= 0 Then Exit Sub        ' taken already (PadVanHeal): a late timer",
                 "\tpadVanComing = padVanComing - 1",
                 "\tpadVanUp = padVanUp + 1",
                 "\tPadVanUpperSw",
                 "\tPadVanFlow",
                 "End Sub",
                 "",
                 "Sub PadVanUpperSw"});
    append(out, up_sw);
    append(out, {"End Sub",
                 "",
                 "' UPPER LOCK is the post under the upper section: while it is down the balls",
                 "' there roll on to LOWER LOCK, one after another as the lower place has room.",
                 "' The game holds it down ~5 s to start Ninja Pizza Multiball and expects all",
                 "' of them out; one ball per pulse used up its retries and it called UPPER",
                 "' LOCK, then LOWER LOCK, a DEVICE MALFUNCTION (emulator)",
                 "Sub PadVanDrop(Enabled)",
                 "\tpadVanPost = Enabled",
                 "\tPadVanFlow",
                 "End Sub",
                 "",
                 "' A step the timer queue lost would leave a ball between two places for good:",
                 "' core.vbs keeps 50 timers at most and drops the rest without a word. The game",
                 "' then fires the lock again and again, calls it a malfunction, and holds the",
                 "' next game back until Visual Pinball restarts (emulator). Every lock",
                 fmt("' coil, and the lamp tick, take any step overdue by %d ms and say so in the", HEAL_MS),
                 "' controller log. Before PAD-1963 only the coils did: at game over the game",
                 "' fires none, so a ball stayed hidden and came out in the next game's multiball",
                 "Sub PadVanHeal",
                 fmt("\tIf padVanComing > 0 And GameTime - padVanComeT > %d Then", HEAL_MS),
                 "\t\tpadVanComeT = GameTime",
                 "\t\tController.PadNote = \"lock: a ball shot in never reached its place; put there now\"",
                 "\t\tPadVanRest",
                 "\tEnd If",
                 fmt("\tIf padVanFalling > 0 And GameTime - padVanFallT > %d Then", HEAL_MS),
                 "\t\tpadVanFallT = GameTime",
                 "\t\tController.PadNote = \"lock: a ball rolling down never reached LOWER LOCK; put there now\"",
                 "\t\tPadVanLand",
                 "\tEnd If"});
    if (const string post = lair_post_name(m); !post.empty())
        append(out, {fmt("\tIf %s.Enabled And Not padLairHeld And GameTime - padLairArmT > %d Then", post.c_str(), LAIR_ARM_MS + HEAL_MS),
                     "\t\t" + post + ".Enabled = False        ' its disarm was lost: a ball coming up the lane would stop on it",
                     "\tEnd If"});
    append(out, {"End Sub",
                 "",
                 "Sub PadVanFlow",
                 "\tPadVanHeal",
                 fmt("\tIf padVanPost And padVanUp > 0 And bsVan.Balls + padVanFalling < %zu Then", van.size()),
                 "\t\tpadVanUp = padVanUp - 1",
                 "\t\tPadVanUpperSw",
                 "\t\tpadVanFalling = padVanFalling + 1",
                 "\t\tpadVanFallT = GameTime",
                 fmt("\t\tvpmTimer.AddTimer %d, \"PadVanLand '\"   ' the roll down to LOWER LOCK", VAN_ROLL_MS),
                 "\tEnd If",
                 "End Sub",
                 "",
                 "Sub PadVanLand",
                 "\tIf padVanFalling <= 0 Then Exit Sub        ' taken already (PadVanHeal): a late timer",
                 "\tpadVanFalling = padVanFalling - 1",
                 "\tbsVan.Balls = bsVan.Balls + 1",
                 "\tbsVan.Update        ' on LOWER LOCK now, so its coil can let it out at once",
                 "\tPadVanFlow",
                 "End Sub",
                 ""});
    append(out, lair_subs(m, van));
    append(out, {"' LOWER LOCK: the van gives back one ball (LOWER LOCK " + join_ints(van, "/") + "); with the post",
                 "' still down the next one rolls on",
                 "Sub PadVanOut(Enabled)",
                 "\tIf Enabled Then PadVanHeal",
                 "\tIf Enabled And padLairHeld Then",
                 "\t\tPadLairOut",
                 "\t\tPadVanFlow",
                 "\tElseIf Enabled Then",
                 "\t\tIf bsVan.Balls > 0 Then",
                 "\t\t\tpizzavanshake",
                 "\t\t\tpizzavan.blenddisablelighting = 0.1",
                 "\t\tEnd If",
                 "\t\tbsVan.ExitSol_On",
                 "\t\tPadVanFlow",
                 "\tEnd If",
                 "End Sub",
                 "",
                 "' KRANG: the coil that shakes Krang on the machine shakes the table's",
                 "Sub PadKrang(Enabled)",
                 "\tIf Enabled Then",
                 "\t\tPikachuShake",
                 "\tEnd If",
                 "End Sub",
                 ""});
    append(out, trigger_subs(m));
    append(out, {"' at most as many shadows / rolling sounds as the table made objects for",
                 "Function PadMin(a, b)",
                 "\tIf a < b Then",
                 "\t\tPadMin = a",
                 "\tElse",
                 "\t\tPadMin = b",
                 "\tEnd If",
                 "End Function",
                 "",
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
                 "\t\t\tIf parts(0) = \"down\" Then table1_KeyDown CInt(parts(1))",
                 "\t\t\tIf parts(0) = \"up\" Then table1_KeyUp CInt(parts(1))",
                 "\t\tEnd If",
                 "\tLoop",
                 "\tf.Close",
                 "\tfso.DeleteFile p",
                 "End Sub",
                 ""});
    return out;
}

// The table's exit sub stops the game, B2S.Server and DOF (UnSpike.vbs's PadStopB2S): the
// tribute table has none, so closing it left the cabinet's DOF toys lit.
string exit_sub(const string& text, string& how) {
    static const std::regex have_re(R"([ \t]*Sub[ \t]+\w+_Exit\b[^\n]*\n)", RI);
    static const std::regex end_re(R"([ \t]*End[ \t]+Sub\b)", RI);
    static const std::regex stop_re(R"(\bController\.Stop\b)", RI);
    static const std::regex key_re(R"([ \t]*Sub[ \t]+(\w+)_KeyDown\b)", RI);
    size_t at, len;
    if (search_ml(text, have_re, 0, at, len)) {
        const size_t he = at + len;
        size_t eat, elen;
        const size_t stop_end = search_ml(text, end_re, he, eat, elen) ? eat : text.size();
        const bool stops = search(text.substr(he, stop_end - he), stop_re);
        Strs body = {string("\t") + EXIT_MARK, "\tOn Error Resume Next"};
        if (!stops) body.push_back("\tController.Stop");
        body.push_back("\tPadStopB2S");
        how = "its exit sub also stops B2S and DOF";
        return text.substr(0, he) + join(body, "\n") + "\n" + text.substr(he);
    }
    std::smatch km;
    const string table = search_ml(text, key_re, 0, at, len, &km) ? km[1].str() : "table1";
    Strs body = {"", "Sub " + table + "_Exit", string("\t") + EXIT_MARK, "\tOn Error Resume Next", "\tController.Stop", "\tPadStopB2S",
                 "End Sub", ""};
    how = table + "_Exit stops the game, B2S and DOF";
    return text + join(body, "\n");
}

bool patch_script(const string& src, const json::Value& m, string& text, Strs& rep, string& err) {
    Strs out;
    std::map<int, int> rewrite, flash;
    std::map<string, int> by_obj, extra;
    entries(m["switch_rewrite"], [&](const string& k, const json::Value& v) { rewrite[atoi(k.c_str())] = v.i(); });
    entries(m["switch_by_object"], [&](const string& k, const json::Value& v) { by_obj[lower(k)] = v.i(); });
    entries(m["switch_extra"], [&](const string& k, const json::Value& v) { extra[lower(k)] = v.i(); });
    entries(m["lamp_flasher_numbers"], [&](const string& k, const json::Value& v) { flash[atoi(k.c_str())] = v.i(); });
    const std::vector<int> trough = sw_holds(m, "trough"), van = sw_holds(m, "van");
    std::map<string, int> fobj;  // lamp_flasher_objects, lower case: the lamp that lights each
    entries(m["lamp_flasher_objects"], [&](const string& k, const json::Value& v) { fobj[lower(k)] = v.i(); });
    std::map<int, Moved> moved;  // lamp -> LampFlasher lines that follow their own LED
    int fbranch = 0;             // inside LampFlasher: 1 the "on" half of an If LampState block, 2 the "off" half
    const string ulflip = up_flipper(m);
    const int pizza_sol = pizza_magnet_sol(m);
    bool ulflip_said = false;
    static const std::regex re_iflamp(R"(^if\s+lampstate)");
    static const std::regex re_endif(R"(^end\s+if)");
    static const std::regex re_obj(R"(^([A-Za-z0-9_]+)\s*\.)");
    static const std::regex sw_re(R"((PulseSw\s*\(?\s*|Controller\.Switch\s*\(\s*)(\d+)(\s*\)?))", RI);
    static const std::regex re_sub(R"(^(?:public |private )?sub\s+([A-Za-z0-9_]+))", RI);
    static const std::regex re_usegi(R"(^const usegi\s*=)");
    static const std::regex re_rom(R"x(cgamename\s*=\s*"([^"]*)")x");
    static const std::regex re_solcb(R"(^solcallback\s*\()");
    static const std::regex re_updl(R"(^sub\s+updatelamps\b)");
    static const std::regex re_nfade(R"(^nfadelm?\s)");
    static const std::regex re_lampstate(R"(LampState\s*\(\s*(\d+)\s*\))");
    static const std::regex re_creat(R"(^sub\s+creatballs\b)");
    static const std::regex re_drain(R"(^sub\s+drain_hit\b)");
    static const std::regex re_sw41(R"(^controller\.switch\s*\(\s*41\s*\))");
    static const std::regex re_kdown(R"(^sub\s+table1_keydown\b)");
    static const std::regex re_kup(R"(^sub\s+table1_keyup\b)");
    string cur_sub;  // as written; "\x01drop" = a sub replaced whole
    bool have_cur = false;
    int dropped = 0, edges = 0;
    bool in_update_lamps = false, in_sol_block = false, cabinet_done = false;
    const string lair = m["lair_lane"]["trigger"].type == json::Value::String ? m["lair_lane"]["trigger"].str : "";
    bool bad_flash = false;

    for (const string& raw : split(src)) {
        string line = rstrip_cr(raw);
        const string s = strip(line), low = lower(s);

        // ---- subs replaced whole: skip to their End Sub
        if (have_cur && cur_sub == "\x01drop") {
            if (low == "end sub") have_cur = false;
            continue;
        }
        std::smatch msub;
        const bool is_sub = match(s, re_sub, &msub);
        const bool one_liner = is_sub && ends(low, "end sub");
        if (is_sub) {
            cur_sub = msub[1].str();
            have_cur = true;
        }
        const string sub_low = have_cur ? lower(cur_sub) : "";
        const string cur_py = have_cur ? cur_sub : "None";

        // ---- the header: our system script, our title
        if (starts(low, "executeglobal gettextfile(\"controller.vbs\")")) {
            out.push_back("ExecuteGlobal GetTextFile(\"UnSpike.vbs\")");
            continue;
        }
        if (starts(low, "if err then msgbox \"you need the controller.vbs")) {
            out.push_back("If Err Then MsgBox \"You need UnSpike.vbs beside this table (UnSpike's vpx folder)\"");
            continue;
        }
        if (low == "on error goto 0" && !cabinet_done) {
            cabinet_done = true;
            out.push_back(line);
            append(out, cabinet_lines(m));
            continue;
        }
        if (match(low, re_usegi)) {
            out.push_back("Const UseGI \t\t\t= False   ' UnSpike: GI follows the GI LEDs (PadGiTick)");
            continue;
        }
        if (starts(low, "usevpmdmd") && has(low, "true")) {
            out.push_back("UseVPMDMD = False   ' UnSpike: the game's LCD is the rig's window, not a VPM DMD");
            continue;
        }
        if (starts(low, "const cgamename")) {
            out.push_back("Const cGameName = \"" + m["title"].str + "\"");
            std::smatch r;
            if (search(low, re_rom, &r)) out.push_back("PadB2SName = \"" + r[1].str() + "\"");  // the backglass knows the table by its ROM
            out.push_back("Dim bsTrough, bsVan, padVanUp, padVanComing, padVanFalling, padVanPost, padGiState, padDiscOn, "
                          "padLairHeld, padVanComeT, padVanFallT, padPizzaMag, padULGame, padLairArmT");
            out.push_back("padVanUp = 0 : padVanComing = 0 : padVanFalling = 0 : padVanPost = False : "
                          "padGiState = -1 : padDiscOn = 0 : padLairHeld = False : "
                          "padVanComeT = 0 : padVanFallT = 0 : padULGame = 0 : padLairArmT = 0");
            continue;
        }
        if (starts(low, "loadvpm ")) {
            out.push_back("LoadVPM \"01000000\",\"UnSpike.vbs\",3.10");
            continue;
        }
        if (low == ".createevents \"ttpizza\"" && pizza_sol >= 0) {
            const string ind = lead(line);
            append(out, {ind + "' UnSpike: PizzaTrigger_Hit / _UnHit feed the disc and its magnet (PAD-1950)",
                         ind + "Set padPizzaMag = New cvpmMagnet",
                         ind + fmt("padPizzaMag.InitMagnet PizzaTrigger, %d", PIZZA_MAG_STRENGTH),
                         ind + "padPizzaMag.GrabCenter = False   ' PadPizzaMagnet (" + m["solenoids"][std::to_string(pizza_sol).c_str()]["name"].str + ") switches it"});
            rep.push_back(fmt("pizza disc: a magnet on PizzaTrigger follows solenoid %d (PIZZA MAGNET)", pizza_sol));
            continue;
        }
        // ---- the left flipper coil moves the lower left flipper only: the upper one has its own
        // coil (up_flipper_subs, PAD-1952)
        if (sub_low == "sollflipper" && !ulflip.empty()) {
            const std::regex rot("\\s*:\\s*" + std::regex_replace(ulflip, std::regex(R"([.^$|()\[\]{}*+?\\])"), R"(\$&)") +
                                     "\\.RotateTo(?:End|Start)\\b", RI);
            const string nl = std::regex_replace(line, rot, "");
            if (nl != line) {
                out.push_back(nl);
                if (!ulflip_said) {
                    ulflip_said = true;
                    rep.push_back("upper left flipper: " + ulflip + " follows solenoid 36 (UPPER LEFT FLIPPER), not the left flipper's");
                }
                continue;
            }
        }
        if (starts(low, "vpmnudge.tiltswitch")) {
            out.push_back(fmt("\tvpmNudge.TiltSwitch\t\t= %d   ' TILT PENDULUM", m["cabinet"]["tilt"].i()));
            continue;
        }

        // ---- solenoid callbacks: Data East's go (both blocks), ours come once
        if (match(low, re_solcb)) {
            if (!in_sol_block) {
                in_sol_block = true;
                append(out, gen_sol_callbacks(m));
            }
            continue;
        }

        // ---- lamps: bigger arrays, a bounded ChangedLamps, regenerated inserts
        if (starts(low, "dim ") && has(low, "(340)")) {
            out.push_back(replace_all(line, "(340)", fmt("(%d)", LAMP_ARRAY)));
            continue;
        }
        if (starts(low, "lampstate(chglamp(ii, 0) )")) {
            const string ind = lead(line);
            out.push_back(ind + fmt("If chgLamp(ii, 0) <= %d Then", LAMP_ARRAY));
            out.push_back(ind + "\t" + s);
            continue;
        }
        if (starts(low, "fadinglevel(chglamp(ii, 0) )")) {
            const string ind = lead(line);
            out.push_back(ind + "\t" + s);
            out.push_back(ind + "End If");
            continue;
        }
        if (match(low, re_updl)) {
            out.push_back(line);
            in_update_lamps = true;
            append(out, gen_lamp_lines(m));
            continue;
        }
        if (in_update_lamps) {
            if (low == "end sub") {
                in_update_lamps = false;
                have_cur = false;
                out.push_back(line);
                continue;
            }
            if (match(low, re_nfade)) continue;  // Data East's numbering: regenerated above
            out.push_back(line);                 // Flashc on the backbox lamps, LampFlasher()
            continue;
        }
        if (sub_low == "lampflasher") {
            if (match(low, re_iflamp)) fbranch = 1;
            else if (low == "else") fbranch = fbranch ? 2 : 0;
            else if (match(low, re_endif)) fbranch = 0;
            std::smatch mo;
            if (fbranch && std::regex_search(s, mo, re_obj)) {
                auto fo = fobj.find(lower(mo[1].str()));
                if (fo != fobj.end()) {
                    (fbranch == 1 ? moved[fo->second].on : moved[fo->second].off).push_back(s);
                    continue;
                }
            }
            if (low == "end sub") {
                append(out, moved_flasher_lines(moved));
                for (auto& [lamp, mv] : moved) {
                    std::set<string> names;
                    for (const Strs* half : {&mv.on, &mv.off})
                        for (auto& x : *half) {
                            std::smatch nm;
                            if (std::regex_search(x, nm, std::regex("^[A-Za-z0-9_]+"))) names.insert(nm[0].str());
                        }
                    rep.push_back(fmt("LampFlasher: %s follow lamp %d", join(Strs(names.begin(), names.end()), ", ").c_str(), lamp));
                }
            }
            line = sub_fn(line, re_lampstate, [&](const std::smatch& mm) {
                auto f = flash.find(atoi(mm[1].str().c_str()));
                if (f == flash.end()) {
                    bad_flash = true;
                    return mm[0].str();
                }
                return fmt("LampState(%d)", f->second);
            });
            if (bad_flash) {
                err = "LampFlasher reads a lamp the map's lamp_flasher_numbers does not have: " + strip(line);
                return false;
            }
            out.push_back(line);
            if (low == "end sub") have_cur = false;
            continue;
        }

        // ---- balls: the machine's six in a stack; the table's own trough goes
        if (match(low, re_creat)) {
            append(out, {"Sub CreatBalls()", "\t' UnSpike: the machine's six balls live in bsTrough (table1_Init)", "End Sub"});
            cur_sub = "\x01drop";
            have_cur = true;
            continue;
        }
        if (match(low, re_drain)) {
            append(out, {"Sub Drain_Hit()", "\tPlaySound \"drain\"", "\tbsTrough.AddBall Me        ' TROUGH 1..6 held while the balls sit there",
                         "End Sub"});
            cur_sub = "\x01drop";
            have_cur = true;
            continue;
        }
        if (low == "creatballs" && sub_low == "table1_init") {
            out.push_back(line);
            std::vector<int> van7 = van;
            van7.resize(7, 0);
            append(out, {"",
                         "\t' UnSpike: the machine's trough: six balls on TROUGH 1..6 (+ JAM), out on the TROUGH coil",
                         "\tSet bsTrough = New cvpmBallStack",
                         "\tbsTrough.InitSw 0, " + join_ints(trough, ", "),
                         "\tbsTrough.InitKick BallRelease, 70, 5",
                         "\tbsTrough.InitExitSnd SoundFX(\"BallRelease\",DOFContactors), SoundFX(\"Solenoid\",DOFContactors)",
                         "\tbsTrough.Balls = 6",
                         "",
                         "\t' UnSpike: the lock's lower section: LOWER LOCK held while it holds balls, out on the",
                         "\t' LOWER LOCK coil; the upper section is padVanUp (PadVanIn, PadVanDrop)",
                         "\tSet bsVan = New cvpmBallStack",
                         "\tbsVan.InitSw 0, " + join_ints(std::vector<int>(van7.begin(), van7.begin() + 7), ", "),
                         "\tbsVan.InitKick " + van_exit_kick(m),
                         "\tbsVan.InitExitSnd SoundFX(\"solenoid\",DOFContactors), \"\""});
            continue;
        }
        if (sub_low == "sw41_hit" && match(low, re_sw41)) {
            out.push_back("\tPadVanIn Me        ' the lock's upper section, until UPPER LOCK drops it");
            edges++;
            continue;
        }

        // ---- the keys: the Action button (launch) on the lockbar key, the upper flipper's own
        // button on the left key; the plunger key stays the table's own plunger
        if (match(low, re_kdown)) {
            out.push_back(line);
            append(out, {string("\t") + PLUNGER_MARK, "\tIf keycode = LockBarKey Then", "\t\tController.Switch(swLaunch) = 1", "\tEnd If",
                         "\tIf keycode = LeftFlipperKey Then", "\t\tController.Switch(swULFlip) = 1"});
            if (!ulflip.empty()) append(out, {"\t\tpadULGame = vpmFlips.SolState(2)   ' the game holds it up already", "\t\tvpmFlips.FlipUL True"});
            out.push_back("\tEnd If");
            continue;
        }
        if (match(low, re_kup)) {
            out.push_back(line);
            append(out, {"\tIf keycode = LockBarKey Then", "\t\tController.Switch(swLaunch) = 0", "\tEnd If",
                         "\tIf keycode = LeftFlipperKey Then", "\t\tController.Switch(swULFlip) = 0"});
            if (!ulflip.empty())
                append(out, {"\t\tvpmFlips.FlipUL False", "\t\tIf padULGame And vpmFlips.SolState(2) Then SolULFlipper True   ' still held by the game"});
            out.push_back("\tEnd If");
            continue;
        }

        // ---- the ball shadows and rolling sounds stop at tnob
        if (sub_low == "ballshadowupdate_timer" && low == "for b = 0 to ubound(bot)") {
            out.push_back(replace_all(line, "UBound(BOT)", "PadMin(UBound(BOT), tnob - 1)"));
            continue;
        }
        if (sub_low == "rollingtimer_timer" && low == "for b = 0 to ubound(bot)") {
            out.push_back(replace_all(line, "UBound(BOT)", "PadMin(UBound(BOT), tnob)"));
            continue;
        }

        // ---- the LAIR lane: a ball rolling down it stops on LOWER LOCK 1, as on the machine
        if (!lair.empty() && one_liner && sub_low == lower(lair) + "_hit") {
            out.push_back("Sub " + msub[1].str() + ":PadLairIn Me:End Sub   ' UnSpike: the LAIR lane");
            edges++;
            have_cur = false;
            continue;
        }

        // ---- switch numbers: by the object whose sub sends them, else the rewrite
        const string obj = object_of(sub_low);
        if (auto ob = by_obj.find(obj); have_cur && ob != by_obj.end()) {
            const int sid = ob->second;
            const string line2 = sub_fn(line, sw_re, [&](const std::smatch& mm) {
                const string d = mm[2].str();
                if ((d.size() > 6 ? 1000000 : atoi(d.c_str())) >= 1000) return mm[0].str();
                if (sid == 0) dropped++;
                return mm[1].str() + std::to_string(sid ? 1000 + sid : 0) + mm[3].str();
            });
            if (line2 != line) rep.push_back(cur_py + ": -> " + (sid ? std::to_string(1000 + sid) : "dropped"));
            line = line2;
        } else {
            const string line2 = sub_fn(line, sw_re, [&](const std::smatch& mm) {
                const string d = mm[2].str();
                const int n = d.size() > 6 ? 1000000 : atoi(d.c_str());
                if (n >= 1000 || n == 0) return mm[0].str();
                auto f = rewrite.find(n);
                const int sid = f == rewrite.end() ? 0 : f->second;
                if (sid == 0) {
                    dropped++;
                    return mm[1].str() + "0" + mm[3].str();
                }
                return mm[1].str() + std::to_string(1000 + sid) + mm[3].str();
            });
            if (line2 != line) rep.push_back(cur_py + " (by number): " + strip(line2).substr(0, 70));
            line = line2;
        }

        // ---- edges the Data East script never sent
        if (auto ex = extra.find(sub_low); have_cur && ex != extra.end()) {
            const int sid = 1000 + ex->second;
            if (one_liner && sub_low == "sw40a_hit") {
                // Sub sw40a_Hit:...:End Sub -> the same, plus RAMP RIGHT EXIT after it
                const string body = rstrip(line);
                if (!ends(lower(body), ":end sub")) {
                    err = "sw40a_Hit is not the one-line sub this patcher knows";
                    return false;
                }
                line = body.substr(0, body.size() - 8) + fmt(":vpmTimer.AddTimer 400, \"vpmTimer.PulseSw %d '\":End Sub", sid);
                out.push_back(line + "   ' UnSpike: RIGHT RAMP ENTER held, RAMP RIGHT EXIT 400 ms on");
                edges++;
                have_cur = false;
                continue;
            }
            if (one_liner) {
                err = cur_sub + " is a one-line sub; the patcher adds its edge inside a sub";
                return false;
            }
            out.push_back(line);
            if (is_sub) {
                static const std::map<string, string> names = {{"leftslingshot_slingshot", "LEFT SLINGSHOT"},
                                                               {"rightslingshot_slingshot", "RIGHT SLINGSHOT"},
                                                               {"portalentre_hit", "LEFT RAMP ENTER OPTO"},
                                                               {"trigger001_hit", "VAN ENTER OPTO"}};
                auto nm = names.find(sub_low);
                out.push_back(fmt("\tvpmTimer.PulseSw %d   ' UnSpike: ", sid) + (nm == names.end() ? "" : nm->second));
                edges++;
            }
            if (low == "end sub") have_cur = false;
            continue;
        }

        out.push_back(line);
        if (one_liner || low == "end sub") have_cur = false;
    }

    text = join(out, "\n") + join(pad_subs(m), "\n");
    if (truthy(m.get("glider"))) {
        text += "\n" + join(glider_subs(m["glider"]), "\n");
        rep.push_back(fmt("glider: steered by the servo (lamp %d), deck reports opto %d", m["glider"]["servo"].i(), m["glider"]["opto"].i()));
    }
    string how;
    text = exit_sub(text, how);
    rep.push_back("on close: " + how);
    rep.push_back(fmt("switch edges dropped (no Stern switch): %d; edges added: %d", dropped, edges));
    return true;
}

// One retrofit Light: `src` cloned to `at`, then given the map's own `fields` for it (a float
// as <f, an int as <i), those the clone has.
bool retrofit_light(const Bytes& src, const string& name, const json::Value& v, Bytes& item, string& err) {
    item = clone_item(src, name, v["at"][0].d(), v["at"][1].d());
    std::set<string> have;
    for (auto& r : biff_records(item, 4)) have.insert(r.tag);
    std::map<string, Bytes> fields;
    for (auto& [tag, x] : v["fields"].obj)
        if (have.count(tag)) fields[tag] = x.flt ? f32(float(x.num)) : i32(int32_t(x.num));
    if (fields.empty()) return true;
    item = set_fields(item, fields, err);
    return !item.empty();
}

// the part of a primitive's mesh whose picture lies inside `box` (u0, v0, u1, v1): each triangle
// clipped to the box in UV space, every attribute of a cut point taken along its edge. A vertex is
// Visual Pinball's 8 floats (x, y, z, nx, ny, nz, u, v)
using Vert = std::array<double, 8>;
void clip_mesh(const std::vector<Vert>& verts, const std::vector<uint32_t>& idx, const double box[4], std::vector<Vert>& ov,
               std::vector<uint32_t>& oi) {
    const struct { int axis; double edge; int sign; } planes[] = {{6, box[0], 1}, {6, box[2], -1}, {7, box[1], 1}, {7, box[3], -1}};
    for (size_t k = 0; k + 2 < idx.size(); k += 3) {
        std::vector<Vert> poly = {verts[idx[k]], verts[idx[k + 1]], verts[idx[k + 2]]};
        for (auto& pl : planes) {
            std::vector<Vert> cut;
            for (size_t j = 0; j < poly.size(); j++) {
                const Vert &a = poly[j], &b = poly[(j + 1) % poly.size()];
                const double da = pl.sign * (a[pl.axis] - pl.edge), db = pl.sign * (b[pl.axis] - pl.edge);
                if (da >= 0) cut.push_back(a);
                if ((da >= 0) != (db >= 0)) {
                    const double t = da / (da - db);
                    Vert c;
                    for (int q = 0; q < 8; q++) c[q] = a[q] + t * (b[q] - a[q]);
                    cut.push_back(c);
                }
            }
            poly.swap(cut);
            if (poly.size() < 3) break;
        }
        if (poly.size() < 3) continue;
        const uint32_t base = uint32_t(ov.size());
        ov.insert(ov.end(), poly.begin(), poly.end());
        for (uint32_t j = 1; j + 1 < poly.size(); j++) oi.insert(oi.end(), {base, base + j, base + j + 1});  // a fan keeps the winding
    }
}

// a zlib stream of stored blocks (Visual Pinball inflates any valid zlib stream)
Bytes zlib_store(const Bytes& d) {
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
    for (unsigned char c : d) {
        a = (a + c) % 65521;
        b = (b + a) % 65521;
    }
    const uint32_t ad = b << 16 | a;
    for (int k = 3; k >= 0; k--) o += char(ad >> (k * 8) & 255);
    return o;
}

// PAD-1914: a lit copy of part of a sign. `src` is the sign primitive; the copy keeps only the part
// of its picture in v["uv"], sits `lift` over its face, draws additively and unlit, is not static,
// and starts hidden: the lamp sub shows it while its LED is lit (PadLitOverlay)
bool lit_overlay(const Bytes& src, const string& name, const json::Value& v, Bytes& item, string& err) {
    std::map<string, Bytes> rec;
    for (auto& r : item_records(src, 4)) rec.emplace(r.tag, r.payload);
    auto i32_of = [&](const char* tag) {
        int32_t x = 0;
        if (rec[tag].size() >= 4) memcpy(&x, rec[tag].data(), 4);
        return x;
    };
    const int nv = i32_of("M3VN"), ni = i32_of("M3FN");
    Bytes vb, ib;
    if (!zlib_inflate(rec["M3CX"], vb) || !zlib_inflate(rec["M3CI"], ib) || nv <= 0 || ni <= 0 || vb.size() < size_t(nv) * 32) {
        err = name + ": " + v["clone"].str + " has no compressed mesh to cut";
        return false;
    }
    std::vector<Vert> verts(nv);
    for (int k = 0; k < nv; k++)
        for (int q = 0; q < 8; q++) {
            float f;
            memcpy(&f, vb.data() + k * 32 + q * 4, 4);
            verts[k][q] = f;
        }
    const bool wide16 = ib.size() == size_t(ni) * 2;
    if (!wide16 && ib.size() < size_t(ni) * 4) { err = name + ": " + v["clone"].str + "'s mesh indices are short"; return false; }
    std::vector<uint32_t> idx(ni);
    for (int k = 0; k < ni; k++) {
        if (wide16) { uint16_t x; memcpy(&x, ib.data() + k * 2, 2); idx[k] = x; }
        else memcpy(&idx[k], ib.data() + k * 4, 4);
        if (idx[k] >= uint32_t(nv)) { err = name + ": " + v["clone"].str + "'s mesh is not whole"; return false; }
    }
    const double box[4] = {v["uv"][0].d(), v["uv"][1].d(), v["uv"][2].d(), v["uv"][3].d()};
    std::vector<Vert> cv;
    std::vector<uint32_t> ci;
    clip_mesh(verts, idx, box, cv, ci);
    if (ci.empty()) { err = name + ": nothing of the picture lies in its uv"; return false; }
    const double lift = v.get("lift") ? v["lift"].d() : 0.05;
    Bytes nvb, nib;
    for (auto& p : cv) {
        const float f[8] = {float(p[0] + lift * p[3]), float(p[1] + lift * p[4]), float(p[2] + lift * p[5]),
                            float(p[3]), float(p[4]), float(p[5]), float(p[6]), float(p[7])};
        nvb.append(reinterpret_cast<const char*>(f), 32);
    }
    for (uint32_t x : ci) {
        if (cv.size() < 65536) { const uint16_t h = uint16_t(x); nib.append(reinterpret_cast<const char*>(&h), 2); }
        else nib.append(reinterpret_cast<const char*>(&x), 4);
    }
    const Bytes cx = zlib_store(nvb), cj = zlib_store(nib);
    std::map<string, Bytes> fields = {
        {"M3VN", i32(int32_t(cv.size()))}, {"M3CY", i32(int32_t(cx.size()))}, {"M3CX", cx},
        {"M3FN", i32(int32_t(ci.size()))}, {"M3CJ", i32(int32_t(cj.size()))}, {"M3CI", cj},
        {"TVIS", i32(0)},                    // hidden until its LED lights
        {"ISTO", i32(0)},                    // not a toy
        {"CLDR", i32(0)}, {"HTEV", i32(0)},  // never in the ball's way
        {"ADDB", i32(1)}};                   // adds its light to the sign under it
    // as bright as its picture, whatever the GI: DILT (10.8's float) or the older DILI
    fields[rec.count("DILT") ? "DILT" : "DILI"] = f32(1.0f);
    // not static: Visual Pinball draws a static primitive once, up front, so one shown later never appears
    if (rec.count("STRE")) fields["STRE"] = i32(0);
    if (v.get("COLR")) fields["COLR"] = i32(int32_t(v["COLR"].i()));
    float x = 0, y = 0;
    if (rec.count("VPOS") && rec["VPOS"].size() >= 8) {
        memcpy(&x, rec["VPOS"].data(), 4);
        memcpy(&y, rec["VPOS"].data() + 4, 4);
    }
    item = set_fields(clone_item(src, name, x, y), fields, err);
    return !item.empty();
}

bool retrofit_items(const Table& t, const json::Value& m, std::vector<Bytes>& items, Strs& rep, string& err) {
    std::map<string, std::pair<string, const Bytes*>> by_name;  // lower-case names
    for (auto& d : t.items) {
        const ItemInfo ii = item_info(d);
        by_name[lower(ii.name)] = {ii.kind, &d};
    }
    auto source = [&](const string& name, const char* kind) -> const Bytes* {
        auto it = by_name.find(lower(name));
        if (it == by_name.end() || it->second.first != kind) {
            err = "the table has no " + string(kind) + " named " + name;
            return nullptr;
        }
        return it->second.second;
    };
    for (auto& [name, v] : m["lit_overlays"].obj) {
        if (note(name)) continue;
        if (!by_name.count(lower(v["clone"].str))) {  // another cut of the table, without that sign
            rep.push_back(name + " left out: the table has no " + v["clone"].str + " to light");
            continue;
        }
        const Bytes* src = source(v["clone"].str, "Primitive");
        if (!src) return false;
        Bytes item;
        if (!lit_overlay(*src, name, v, item, err)) return false;
        items.push_back(item);
    }
    const auto& rl = m["retrofit_lights"];
    for (auto& [name, v] : rl["lights"].obj) {
        string clone = v.get("clone") ? v["clone"].str : rl["clone"].str;
        if (!by_name.count(lower(clone))) clone = rl["clone"].str;  // another cut of the table: the map's own template
        const Bytes* src = source(clone, "Light");
        if (!src) return false;
        Bytes item;
        if (!retrofit_light(*src, name, v, item, err)) return false;
        items.push_back(item);
    }
    for (auto& [name, v] : m["retrofit_triggers"].obj) {
        if (note(name)) continue;
        const Bytes* src = source(v["clone"].str, "Trigger");
        if (!src) return false;
        items.push_back(clone_item(*src, name, v["at"][0].d(), v["at"][1].d()));
    }
    if (truthy(m["lair_lane"].get("post"))) {  // the LAIR lane's LOWER LOCK post: a hidden kicker, off until a ball comes down
        const auto& post = m["lair_lane"]["post"];
        const Bytes* src = source(post["clone"].str, "Kicker");
        if (!src) return false;
        Bytes item = set_fields(clone_item(*src, post["name"].str, post["at"][0].d(), post["at"][1].d()),
                                {{"EBLD", i32(0)}, {"TMON", i32(0)}}, err);
        if (item.empty()) return false;
        items.push_back(item);
    }
    if (truthy(m.get("van_exit"))) {  // where the lock lets its balls out: a hidden kicker that never catches one
        const auto& ex = m["van_exit"];
        const Bytes* src = source(ex["clone"].str, "Kicker");
        if (!src) return false;
        Bytes item = set_fields(clone_item(*src, ex["name"].str, ex["at"][0].d(), ex["at"][1].d()), {{"EBLD", i32(0)}, {"TMON", i32(0)}}, err);
        if (item.empty()) return false;
        items.push_back(item);
    }
    for (auto& [name, v] : m["retrofit_timers"].obj) {
        if (note(name)) continue;
        const Bytes* src = source(v["clone"].str, "Timer");
        if (!src) return false;
        Bytes item = set_fields(clone_item(*src, name, 0, 0), {{"TMON", i32(1)}, {"TMIN", i32(v["interval_ms"].i())}}, err);
        if (item.empty()) return false;
        items.push_back(item);
    }
    return true;
}

}  // namespace

std::vector<std::string> turtles_glider_subs(const json::Value& glider) { return glider_subs(glider); }

bool patch_turtles(const Table& t, const json::Value& m, Patched& out, std::string& err) {
    string text;
    if (!patch_script(t.script(), m, text, out.report, err)) return false;
    out.script = mute_music(text, out.report);
    out.streams = mute_sounds(t, m, out.report);
    return retrofit_items(t, m, out.items, out.report, err);
}

}  // namespace unspike::vpx
