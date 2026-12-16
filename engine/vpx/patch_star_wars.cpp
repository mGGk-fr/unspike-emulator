// patch_star_wars.cpp - TreeFarmerCharlie / llyrric / Dazz's "Star Wars LE (Stern 2017)
// v0.9.1 VR TFC MOD PinMAME nFozzy" (VPUniverse 33760), pointed at the LE card
// UnSpike runs instead of VPMU's swars_131h set.
//
// The table already speaks the manual's numbers (switches, Driver Reference
// coils, Light Reference lamps). The controller translates those through
// star_wars_le.vpxmap.json, so this patcher only changes the bootstrap:
//
//   script   controller.vbs + spike2.vbs (VPMU) -> UnSpike.vbs;
//            cGameName swars_131h -> star_wars_le, the backglass stays SW2017;
//            the cabinet switches UnSpike.vbs assigns (Godzilla's) become this
//            card's, after LoadVPM, which is what overwrites them;
//            GetMech(0), when it is a motor place in thousandths of an input
//            bit, becomes the degrees the fork drawing expects.
//            The playfield LCD (QLcdScreen) and the VR backbox (VRCab_Insider)
//            are flashers linked to ctrl://VPMU/display. VPX 10.8 does not
//            paint that link. The firmware's display 0 is the backbox and
//            display 2 is the playfield panel, so each frame of Timer1 copies
//            the matching window onto each flasher (VideoCapUpdate, by the
//            window's exact title).
//
// Physics, lamps, coils, sounds and the VLM stay the table's.
#include "patch_rom.h"
#include "textutil.h"
#include "version.h"

namespace unspike::vpx {
namespace {

using namespace txt;

// UnSpike.vbs assigns Godzilla's cabinet while it loads. The table's own
// KeyDown and vpmKeyDown run after that, so these have to follow LoadVPM.
Strs cabinet_lines(const json::Value& cab) {
    const int start = cab["start"].i(), tilt = cab["tilt"].i(), slam = cab["slam"].i();
    const int launch = cab["launch"].i(), left = cab["left_flipper"].i(), right = cab["right_flipper"].i();
    const int coin = cab["coin"].i();
    const int coin2 = cab["coin_center"].i() ? cab["coin_center"].i() : coin + 1;
    const int coin3 = cab["coin_right"].i() ? cab["coin_right"].i() : coin + 2;
    return {
        "' UnSpike: this card's cabinet. UnSpike.vbs assigns Godzilla's as it loads, and the",
        "' flipper buttons are not those (a staged key would otherwise close the right EOS).",
        fmt("swStartButton = %d : swTilt = %d : swSlamTilt = %d", start, tilt, slam),
        fmt("swCoin1 = %d : swCoin2 = %d : swCoin3 = %d : swLaunch = %d", coin, coin2, coin3, launch),
        fmt("swLRFlip = %d : swLLFlip = %d : swULFlip = 0 : swURFlip = 0", right, left),
    };
}

bool patch_script(const Bytes& script, const json::Value& m, string& text, Strs& rep, string& err) {
    const string src(script.begin(), script.end());
    const bool crlf = src.find("\r\n") != string::npos;
    const auto& cab = m["cabinet"];
    for (const char* k : {"start", "tilt", "slam", "launch", "left_flipper", "right_flipper", "coin"}) {
        if (!cab[k].i()) {
            err = string("star_wars_le.vpxmap.json cabinet has no ") + k;
            return false;
        }
    }
    bool game = false, load = false, ctrl = false, mech = false, vpmu = false, lcd = false;
    Strs out;
    for (string line : split(src, '\n')) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const string body = lstrip(line);
        const string low = lower(body);
        if (has(low, "cgamename") && has(low, "swars_131h")) {
            out.push_back("Const cGameName = \"star_wars_le\"\t' UnSpike: the LE card (was swars_131h)");
            // the table is Option Explicit, and PadStartB2S reads this while LoadVPM runs
            out.push_back("Dim PadB2SName : PadB2SName = \"SW2017\"\t' UnSpike: the backglass name, not the card");
            game = true;
            continue;
        }
        if (has(low, "spike2usevpmu")) {
            out.push_back("' UnSpike runs the card itself. Left unset, a leftover spike2.vbs would start VPMU.");
            vpmu = true;
            continue;
        }
        if (has(low, "executeglobal") && has(low, "controller.vbs")) {
            out.push_back(replace_all(line, "controller.vbs", "UnSpike.vbs"));
            ctrl = true;
            continue;
        }
        if (has(low, "controller.vbs") && has(low, "msgbox")) {
            out.push_back("If Err Then MsgBox \"You need UnSpike.vbs beside this table (UnSpike's Visual Pinball connector)\"");
            continue;
        }
        if (has(low, "loadvpmalt") && has(low, "spike2.vbs")) {
            out.push_back("LoadVPM \"01000000\", \"UnSpike.vbs\", 3.10");
            append(out, cabinet_lines(cab));
            load = true;
            continue;
        }
        if (low == "controller.stop") {
            out.push_back(line + " : PadStopB2S");
            continue;
        }
        if (body == "Sub Timer1_Timer : PinMAMETimer_Timer : End Sub") {
            // The screen copy runs first: an error in the lamp update must not skip it.
            out.push_back("Sub Timer1_Timer : PadLcdShow : PinMAMETimer_Timer : End Sub");
            lcd = true;
            continue;
        }
        if (body == "Timer1.Enabled = True") {
            out.push_back(line);
            out.push_back("\tPadLcdShow");
            continue;
        }
        if (body == "p = Controller.GetMech(0)") {
            out.push_back(line);
            const string pad = lead(line);
            // home/mid/up are node 9 inputs 5/6/7. An end-stop motor publishes thousandths of
            // that input bit (5000, 6000, 7000); the drawing wants degrees 0, 120, 240.
            // A value already in 0..359 (or 0, while the motor has not reported) is left as it is.
            out.push_back(pad + "' UnSpike: thousandths of an input bit (home 5, mid 6, up 7) -> degrees");
            out.push_back(pad + "If p >= 4000 And p <= 9000 Then p = (p / 1000 - 5) * 120");
            mech = true;
            continue;
        }
        out.push_back(line);
    }
    Strs missing;
    if (!game) missing.push_back("cGameName swars_131h");
    if (!load) missing.push_back("LoadVPMALT spike2.vbs");
    if (!ctrl) missing.push_back("ExecuteGlobal controller.vbs");
    if (!mech) missing.push_back("GetMech(0)");
    if (!lcd) missing.push_back("Timer1_Timer");
    if (!missing.empty()) {
        err = "the script is not the Star Wars LE v0.9.1 VPMU table: no " + join(missing, ", ");
        return false;
    }
    const string nl = crlf ? "\r\n" : "\n";
    // VPX 10.8's VideoCapUpdate finds the window by this exact title and copies
    // its client area onto the flasher. Width and height are the texture size.
    // Display 2 is the playfield panel; display 0 is the backbox.
    const string play = "VideoCapUpdate = \"" + string(UNSPIKE_PLAYFIELD_TITLE) + "\"";
    const string back = "VideoCapUpdate = \"" + string(UNSPIKE_SCREEN_TITLE) + "\"";
    out.push_back("");
    out.push_back("' UnSpike: QLcdScreen is the machine's second display (display 2, the playfield");
    out.push_back("' panel) and VRCab_Insider is the backbox. This Visual Pinball does not paint the");
    out.push_back("' VPMU link, so copy each window onto its flasher.");
    out.push_back("Sub PadLcdShow");
    out.push_back("\tOn Error Resume Next");
    out.push_back("\tQLcdScreen.VideoCapWidth = 960 : QLcdScreen.VideoCapHeight = 540");
    out.push_back("\tQLcdScreen." + play);
    out.push_back("\tVRCab_Insider.VideoCapWidth = 960 : VRCab_Insider.VideoCapHeight = 540");
    out.push_back("\tVRCab_Insider." + back);
    out.push_back("End Sub");
    text = join(out, nl);
    rep.push_back("bootstrap: swars_131h -> star_wars_le, spike2.vbs -> UnSpike.vbs");
    rep.push_back(vpmu ? "Spike2UseVPMU removed" : "Spike2UseVPMU was not in the script");
    rep.push_back("cabinet switches set after LoadVPM; GetMech(0) converted when it is a motor place");
    rep.push_back("playfield LCD copies display 2; VR backbox copies the main screen");
    return true;
}

}  // namespace

bool patch_star_wars(const Table& t, const json::Value& m, Patched& out, std::string& err) {
    string text;
    if (!patch_script(t.script(), m, text, out.report, err)) return false;
    out.script.assign(text.begin(), text.end());
    return true;
}

}  // namespace unspike::vpx
