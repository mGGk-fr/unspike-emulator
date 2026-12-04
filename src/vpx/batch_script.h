// batch_script.h - spike2-vpx's padmigrate.batch_table_script (MIT, (c) D. Vanderburgh,
// A. J. Bergh), ported: the generated lamp loop of a patched table (patch_shadow,
// patch_metallica) reads one frame per tick - the lamps it maps and the steppers'
// positions - through Controller.PadLampFrame, and a few known polling sites (Metallica's
// PadSync, its magnet and drum clock, Batman 66's turntable switches) send or read their
// switches in one call. The controller answers PadBatchVersion >= 1 (controller.cpp);
// against one that does not, PadInitFrame leaves PadBatchApi False and every read falls
// back to the scalar call, so the table still plays.
//
// The text is matched as spike2-vpx writes it, so a patched script comes out the same
// from both (only ASCII is matched; a script with CRLF keeps CRLF).
#pragma once
#include <string>

namespace unspike::vpx {

namespace batch_detail {

using std::string;

inline bool at_line_start(const string& t, size_t p) { return p == 0 || t[p - 1] == '\n'; }
inline bool at_line_end(const string& t, size_t p) { return p == t.size() || t[p] == '\n'; }

// the first `what` (a whole line start) at or after `from`, string::npos if none
inline size_t find_line(const string& t, const string& what, size_t from = 0) {
    for (size_t p = t.find(what, from); p != string::npos; p = t.find(what, p + 1))
        if (at_line_start(t, p)) return p;
    return string::npos;
}

inline bool replace_once(string& t, const string& from, const string& to) {
    const size_t p = t.find(from);
    if (p == string::npos) return false;
    t.replace(p, from.size(), to);
    return true;
}

inline const char kFrameScript[] =
    "\n"
    "' SPIKE 2 VPX batched state\n"
    "Dim PadBatchApi, PadFrameMechs, PadFrameAt\n"
    "Sub PadInitFrame(lights, callbacks)\n"
    "\tPadBatchApi = False\n"
    "\tOn Error Resume Next\n"
    "\tErr.Clear\n"
    "\tPadBatchApi = (Controller.PadBatchVersion >= 1)\n"
    "\tIf PadBatchApi Then\n"
    "\t\tController.PadFrameLamps lights.Keys, callbacks.Keys\n"
    "\t\tSet PadFrameMechs = CreateObject(\"Scripting.Dictionary\")\n"
    "\tEnd If\n"
    "\tIf Err.Number <> 0 Then PadBatchApi = False\n"
    "\tErr.Clear\n"
    "\tOn Error Goto 0\n"
    "End Sub\n"
    "Function PadReadLampFrame()\n"
    "\tDim frame, i, k\n"
    "\tIf Not PadBatchApi Then\n"
    "\t\tPadReadLampFrame = Controller.ChangedLamps\n"
    "\t\tExit Function\n"
    "\tEnd If\n"
    "\tframe = Controller.PadLampFrame\n"
    "\tPadFrameAt = GameTime\n"
    "\tIf IsArray(frame) Then\n"
    "\t\tFor i = 0 To UBound(frame)\n"
    "\t\t\tk = CStr(frame(i, 0))\n"
    "\t\t\tIf Left(k, 5) = \"mech:\" Then PadFrameMechs(k) = frame(i, 1)\n"
    "\t\tNext\n"
    "\tEnd If\n"
    "\tPadReadLampFrame = frame\n"
    "End Function\n"
    "Function PadReadMech(n, maxAge)\n"
    "\tIf PadBatchApi And (GameTime - PadFrameAt < maxAge) Then\n"
    "\t\tIf PadFrameMechs.Exists(\"mech:\" & n) Then\n"
    "\t\t\tPadReadMech = PadFrameMechs(\"mech:\" & n)\n"
    "\t\t\tExit Function\n"
    "\t\tEnd If\n"
    "\tEnd If\n"
    "\tPadReadMech = Controller.GetMech(n)\n"
    "End Function\n";

// Metallica's PadSync (patch_metallica), scalar and batched
inline const char kMetallicaSyncHead[] =
    "Sub PadSync\n\tDim i\n"
    "\tController.Switch(1070) = 1 : Controller.Switch(1071) = 1 : Controller.Switch(1076) = 0\n"
    "\tController.Switch(1075) = (sw21.BallCntOver > 0)\n"
    "\tController.Switch(1074) = (sw20.BallCntOver > 0)\n"
    "\tController.Switch(1073) = (sw19.BallCntOver > 0)\n"
    "\tController.Switch(1072) = (sw18.BallCntOver > 0)\n"
    "\tFor i = 0 To UBound(DTArray)\n"
    "\t\tController.Switch(DTArray(i).sw) = DTArray(i).isDropped";
inline const char kMetallicaSyncTail[] =
    "\n\tNext\n"
    "\tController.Switch(1093) = (CrossPos >= CrossMax)\n"
    "\tController.Switch(1092) = (CrossPos <= CrossMin)\nEnd Sub";
inline const char kMetallicaBatch[] =
    "Sub PadSync\n"
    "\tDim edges, i, at\n"
    "\tedges = Array(1070, 1, 1071, 1, 1076, 0, _\n"
    "\t\t1075, sw21.BallCntOver > 0, 1074, sw20.BallCntOver > 0, _\n"
    "\t\t1073, sw19.BallCntOver > 0, 1072, sw18.BallCntOver > 0)\n"
    "\tat = UBound(edges) + 1\n"
    "\tReDim Preserve edges(at + 2 * (UBound(DTArray) + 1) + 3)\n"
    "\tFor i = 0 To UBound(DTArray)\n"
    "\t\tedges(at) = DTArray(i).sw\n"
    "\t\tedges(at + 1) = DTArray(i).isDropped\n"
    "\t\tat = at + 2\n"
    "\tNext\n"
    "\tedges(at) = 1093 : edges(at + 1) = (CrossPos >= CrossMax)\n"
    "\tedges(at + 2) = 1092 : edges(at + 3) = (CrossPos <= CrossMin)\n"
    "\tIf PadBatchApi Then\n"
    "\t\tController.PadSwitchBatch edges\n"
    "\tElse\n"
    "\t\tFor i = 0 To UBound(edges) Step 2\n"
    "\t\t\tController.Switch(edges(i)) = edges(i + 1)\n"
    "\t\tNext\n"
    "\tEnd If\n"
    "End Sub";

// _METALLICA_SYNC: the scalar PadSync, its drop-target line with any trailing comment
inline void batch_metallica_sync(string& t) {
    for (size_t p = find_line(t, kMetallicaSyncHead); p != string::npos; p = find_line(t, kMetallicaSyncHead, p + 1)) {
        size_t q = p + sizeof kMetallicaSyncHead - 1;
        while (q < t.size() && (t[q] == ' ' || t[q] == '\t')) q++;
        if (q < t.size() && t[q] == '\'')
            while (q < t.size() && t[q] != '\n') q++;
        const string tail = kMetallicaSyncTail;
        if (t.compare(q, tail.size(), tail) == 0 && at_line_end(t, q + tail.size())) {
            t.replace(p, q + tail.size() - p, kMetallicaBatch);
            return;
        }
    }
}

// Metallica's magnet: `mode = Controller.GetMech(N)` -> `mode = PadReadMech(N, 1)`
inline void batch_magnet(string& t) {
    const string head = "Sub PadMagnetTimer_Timer()\n\tIf Not IsObject(HMag) Then Exit Sub\n"
                        "\tDim mode, grabbing, grabbed, ball, dx, dy\n\tmode = ";
    const string call = "Controller.GetMech(";
    for (size_t p = find_line(t, head); p != string::npos; p = find_line(t, head, p + 1)) {
        size_t q = p + head.size();
        if (t.compare(q, call.size(), call) != 0) continue;
        size_t d = q + call.size(), e = d;
        while (e < t.size() && t[e] >= '0' && t[e] <= '9') e++;
        if (e == d || e >= t.size() || t[e] != ')' || !at_line_end(t, e + 1)) continue;
        const string n = t.substr(d, e - d);
        t.replace(q, e + 1 - q, "PadReadMech(" + n + ", 1)");
        return;
    }
}

}  // namespace batch_detail

// padmigrate.batch_table_script: the script unchanged when its generated lamp loop is not there
inline std::string batch_table_script(const std::string& script) {
    using namespace batch_detail;
    if (script.find("' SPIKE 2 VPX batched state") != string::npos ||
        script.find("\tchg = Controller.ChangedLamps") == string::npos)
        return script;
    const bool crlf = script.find("\r\n") != string::npos;
    string t;
    t.reserve(script.size() + 4096);
    for (size_t i = 0; i < script.size(); i++)
        if (!(script[i] == '\r' && i + 1 < script.size() && script[i + 1] == '\n')) t += script[i];

    // PadLampsInit, when the line after its End Sub is `Sub PadUpdateLamps`: PadInitFrame at its end
    {
        const string init = "Sub PadLampsInit\n", next = "End Sub\nSub PadUpdateLamps";
        for (size_t p = find_line(t, init); p != string::npos; p = find_line(t, init, p + 1)) {
            const size_t e = find_line(t, "End Sub", p + init.size());
            size_t end = e;   // the first `End Sub` line after the Sub's own
            while (end != string::npos && !at_line_end(t, end + 7)) end = find_line(t, "End Sub", end + 1);
            if (end == string::npos || t.compare(end, next.size(), next) != 0 || !at_line_end(t, end + next.size()))
                continue;
            const string body = t.substr(p, end - p);
            string add;
            if (body.find("\tSet PadCalls = CreateObject(\"Scripting.Dictionary\")") != string::npos)
                add = "\tPadInitFrame PadLamps, PadCalls\n";
            else if (t.find("Dim PadFlash : Set PadFlash = CreateObject(\"Scripting.Dictionary\")") != string::npos)
                add = "\tPadInitFrame PadLamps, PadFlash\n";
            t.insert(end, add);
            break;
        }
    }
    if (t.find("PadInitFrame PadLamps,") == string::npos) return script;

    // PadUpdateLamps' read
    {
        const string head = "Sub PadUpdateLamps\n\tDim ", read = "\tchg = Controller.ChangedLamps";
        bool done = false;
        for (size_t p = find_line(t, head); p != string::npos && !done; p = find_line(t, head, p + 1)) {
            const size_t nl = t.find('\n', p + head.size());
            if (nl == string::npos || nl == p + head.size()) continue;
            const size_t r = nl + 1;
            if (t.compare(r, read.size(), read) == 0 && at_line_end(t, r + read.size())) {
                t.replace(r, read.size(), "\tchg = PadReadLampFrame()");
                done = true;
            }
        }
    }
    if (t.find("\tchg = PadReadLampFrame()") == string::npos) return script;

    batch_metallica_sync(t);
    batch_magnet(t);
    replace_once(t, "Sub PadDrumClockTimer_Timer\n\tDim m, h, f\n\tm = -CLng(Controller.GetMech(0))",
                 "Sub PadDrumClockTimer_Timer\n\tDim m, h, f\n\tm = -CLng(PadReadMech(0, 100))");
    if (t.find("\tIf PadSw(1077) Then want = kTT_TV") != string::npos && t.find("\t\tIf PadSw(1087 - i) Then") != string::npos) {
        replace_once(t, "\tIf PadSw(1077) Then", "\tPadReadBatmanSwitches\n\tIf PadSw(1077) Then");
        replace_once(t, "\tPadSw = CBool(Controller.Switch(n + 0))",
                     "\tIf IsArray(PadBatmanSwitches) Then\n"
                     "\t\tIf (n >= 1077 And n <= 1079) Or (n >= 1082 And n <= 1087) Then\n"
                     "\t\t\tPadSw = CBool(PadBatmanSwitches(n - 1077))\n"
                     "\t\t\tExit Function\n"
                     "\t\tEnd If\n"
                     "\tEnd If\n"
                     "\tPadSw = CBool(Controller.Switch(n + 0))");
        t += "\n"
             "Dim PadBatmanSwitches\n"
             "Sub PadReadBatmanSwitches\n"
             "\tPadBatmanSwitches = Empty\n"
             "\tIf PadBatchApi Then PadBatmanSwitches = Controller.PadGetSwitches(Array(1077, 1078, 1079, _\n"
             "\t\t0, 0, 1082, 1083, 1084, 1085, 1086, 1087))\n"
             "End Sub\n";
    }
    t += "\n";
    t += kFrameScript;
    if (!crlf) return t;
    string out;
    out.reserve(t.size() + t.size() / 16);
    for (char c : t) {
        if (c == '\n') out += '\r';
        out += c;
    }
    return out;
}

}  // namespace unspike::vpx
