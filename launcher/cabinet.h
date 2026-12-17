// cabinet.h - the cabinet buttons the Config page edits. The codes are Windows
// virtual-key codes, the same ones engine/keys.h gives the engine. This copy
// does not include windows.h, so the launcher can build on Linux and macOS.
#pragma once
#include <QString>

struct KeyAct {
    const char* name;
    const char* label;
    unsigned vk;
};

inline constexpr KeyAct kKeys[] = {
    {"start", "Start button", '1'},
    {"tournament", "Tournament start button", '2'},
    {"coin_left", "Coin (left slot)", '5'},
    {"coin_center", "Coin (center slot)", '6'},
    {"coin_right", "Coin (right slot)", '4'},
    {"action", "Lockbar / action button", 0xA2},
    {"flipper_left", "Left flipper button", 0xA0},
    {"flipper_right", "Right flipper button", 0xA1},
    {"service_select", "Test (service Select: enter menu)", '0'},
    {"service_back", "Service (service Back: exit)", '7'},
    {"service_minus", "Volume - (service Minus)", '8'},
    {"service_plus", "Volume + (service Plus)", '9'},
    {"interlock", "48 V switch (coin door interlock)", 0x23},
    {"tilt", "Tilt (pendulum)", 'T'},
    {"slam", "Slam tilt", 0x24},
    {"trough", "Trough full (6 balls)", 'B'},
};
inline constexpr int kKeyCount = int(sizeof kKeys / sizeof kKeys[0]);

inline QString keyName(unsigned vk) {
    if (!vk) return QStringLiteral("(none)");
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return QString(QChar(vk));
    if (vk >= 0x70 && vk <= 0x87) return QStringLiteral("F%1").arg(vk - 0x70 + 1);
    if (vk >= 0x60 && vk <= 0x69) return QStringLiteral("Numpad %1").arg(vk - 0x60);
    switch (vk) {
    case 0xA0: return QStringLiteral("Left Shift");
    case 0xA1: return QStringLiteral("Right Shift");
    case 0xA2: return QStringLiteral("Left Ctrl");
    case 0xA3: return QStringLiteral("Right Ctrl");
    case 0xA4: return QStringLiteral("Left Alt");
    case 0xA5: return QStringLiteral("Right Alt");
    case 0x0D: return QStringLiteral("Enter");
    case 0x20: return QStringLiteral("Space");
    case 0x08: return QStringLiteral("Backspace");
    case 0x09: return QStringLiteral("Tab");
    case 0x1B: return QStringLiteral("Esc");
    case 0x24: return QStringLiteral("Home");
    case 0x23: return QStringLiteral("End");
    case 0x2D: return QStringLiteral("Insert");
    case 0x2E: return QStringLiteral("Delete");
    case 0x21: return QStringLiteral("Page Up");
    case 0x22: return QStringLiteral("Page Down");
    case 0x25: return QStringLiteral("Left");
    case 0x27: return QStringLiteral("Right");
    case 0x26: return QStringLiteral("Up");
    case 0x28: return QStringLiteral("Down");
    case 0x13: return QStringLiteral("Pause");
    default: return QStringLiteral("0x%1").arg(vk, 2, 16, QChar('0')).toUpper();
    }
}
