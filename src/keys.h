// keys.h - the cabinet's buttons and switches that the keyboard drives, shared
// by unspike (the screen window reads the keys) and unspike-launcher (the
// Config page edits them).
//
// Each action names a cabinet function; compat/roms.ini says which of the
// title's switch ids it is (ids are table indexes, different per title), and
// config/keys.ini which key presses it. Default keys follow Visual Pinball's
// usual layout (1 start, 5 coin, Shift flippers, 7/8/9/0 service buttons).
//
// Keys are Windows virtual-key codes, with Shift / Ctrl / Alt split into
// their left and right codes (VK_LSHIFT...), so the two flipper buttons can
// be the two Shift keys.
#pragma once
#include <windows.h>

namespace unspike {

struct KeyAction {
    const char* name;      // in compat/roms.ini's switches= and config/keys.ini
    const wchar_t* label;  // in the launcher
    unsigned vk;           // default key
    bool toggle;           // latching: a press flips it (the 48 V interlock, the trough)
    bool on_at_start;      // latched ON when the game starts (a machine at rest)
};

inline const KeyAction kKeyActions[] = {
    {"start",          L"Start button",                          '1',         false, false},
    {"tournament",     L"Tournament start button",               '2',         false, false},
    {"coin_left",      L"Coin (left slot)",                      '5',         false, false},
    {"coin_center",    L"Coin (center slot)",                    '6',         false, false},
    {"coin_right",     L"Coin (right slot)",                     '4',         false, false},
    {"action",         L"Lockbar / action button",               VK_LCONTROL, false, false},
    {"flipper_left",   L"Left flipper button",                   VK_LSHIFT,   false, false},
    {"flipper_right",  L"Right flipper button",                  VK_RSHIFT,   false, false},
    {"service_select", L"Test (service Select: enter menu)",     '0',         false, false},
    {"service_back",   L"Service (service Back: exit)",          '7',         false, false},
    {"service_minus",  L"Volume - (service Minus)",              '8',         false, false},
    {"service_plus",   L"Volume + (service Plus)",               '9',         false, false},
    {"interlock",      L"48 V switch (coin door interlock)",     VK_END,      true,  true},
    {"tilt",           L"Tilt (pendulum)",                       'T',         false, false},
    {"slam",           L"Slam tilt",                             VK_HOME,     false, false},
    {"trough",         L"Trough full (6 balls)",                 'B',         true,  true},
};
constexpr int kNumKeyActions = int(sizeof kKeyActions / sizeof kKeyActions[0]);

// The key of a WM_KEYDOWN / WM_KEYUP, with Shift / Ctrl / Alt made left or right.
inline unsigned key_from_msg(WPARAM vk, LPARAM lp) {
    const unsigned sc = (unsigned(lp) >> 16) & 0xff;
    const bool ext = (lp >> 24) & 1;
    switch (vk) {
    case VK_SHIFT: return MapVirtualKeyW(sc, MAPVK_VSC_TO_VK_EX);  // VK_LSHIFT / VK_RSHIFT
    case VK_CONTROL: return ext ? VK_RCONTROL : VK_LCONTROL;
    case VK_MENU: return ext ? VK_RMENU : VK_LMENU;
    }
    return unsigned(vk);
}

// A key's name for the user ("Left Shift", "End", "5"), in English whatever
// the Windows language; the key is the physical one (the top-row "1" key is
// '1' even on a French keyboard, where it prints "&").
inline void key_name(unsigned vk, wchar_t* out, int n) {
    if (!vk) { lstrcpynW(out, L"(none)", n); return; }
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) { wsprintfW(out, L"%c", wchar_t(vk)); return; }
    if (vk >= VK_F1 && vk <= VK_F24) { wsprintfW(out, L"F%u", vk - VK_F1 + 1); return; }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) { wsprintfW(out, L"Numpad %u", vk - VK_NUMPAD0); return; }
    static const struct { unsigned vk; const wchar_t* name; } named[] = {
        {VK_LSHIFT, L"Left Shift"}, {VK_RSHIFT, L"Right Shift"}, {VK_LCONTROL, L"Left Ctrl"},
        {VK_RCONTROL, L"Right Ctrl"}, {VK_LMENU, L"Left Alt"}, {VK_RMENU, L"Right Alt"},
        {VK_RETURN, L"Enter"}, {VK_SPACE, L"Space"}, {VK_BACK, L"Backspace"}, {VK_TAB, L"Tab"},
        {VK_ESCAPE, L"Esc"}, {VK_HOME, L"Home"}, {VK_END, L"End"}, {VK_INSERT, L"Insert"},
        {VK_DELETE, L"Delete"}, {VK_PRIOR, L"Page Up"}, {VK_NEXT, L"Page Down"}, {VK_LEFT, L"Left"},
        {VK_RIGHT, L"Right"}, {VK_UP, L"Up"}, {VK_DOWN, L"Down"}, {VK_PAUSE, L"Pause"},
        {VK_CAPITAL, L"Caps Lock"}, {VK_LWIN, L"Left Windows"}, {VK_RWIN, L"Right Windows"},
        {VK_MULTIPLY, L"Numpad *"}, {VK_ADD, L"Numpad +"}, {VK_SUBTRACT, L"Numpad -"},
        {VK_DECIMAL, L"Numpad ."}, {VK_DIVIDE, L"Numpad /"},
    };
    for (auto& k : named)
        if (k.vk == vk) { lstrcpynW(out, k.name, n); return; }
    // punctuation keys: the character the user's layout prints on it
    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
    LONG lp = LONG(sc & 0xff) << 16;
    if ((sc >> 8) == 0xe0 || vk == VK_RCONTROL || vk == VK_RMENU || vk == VK_HOME || vk == VK_END ||
        vk == VK_INSERT || vk == VK_DELETE || vk == VK_PRIOR || vk == VK_NEXT || (vk >= VK_LEFT && vk <= VK_DOWN))
        lp |= 1 << 24;
    if (!GetKeyNameTextW(lp, out, n)) wsprintfW(out, L"key 0x%02X", vk);
}

}  // namespace unspike
