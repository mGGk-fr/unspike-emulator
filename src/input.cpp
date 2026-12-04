// input.cpp - the keyboard as the cabinet's buttons.
//
// The guest's hardware shim (spike2-vpx's hwshim.c) reads the switches the
// game sees from a small shared block, padsw (padsw.h, MIT, (c) A. J. Bergh):
// held[] is the KEYBOARD's region, one byte per switch id of the title, and
// `gen` is bumped after each change. The shim merges it with the scripts'
// region by last edge per id, so this side only ever rewrites held[] whole.
// Under WSL padglhost wrote it; here the screen window does.
//
// The block is a file of the volatile layer (/dev/shm/padsw) the guest maps
// MAP_SHARED, so both sides share the same pages (see memory.cpp).
//
// A MACHINE AT REST. Until the host publishes, the shim holds the coin door's
// 48 V interlock closed and the trough full by itself; once `gen` is non-zero
// the host owns them. So the first publish, before the game even starts,
// carries the latching switches already ON: the hand-over changes nothing.
#include <windows.h>

#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "keys.h"
#include "unspike.h"

namespace unspike {
namespace {
// padsw.h's struct padsw_shm, field offsets (the file is PADSW_BYTES long)
constexpr u32 PADSW_MAGIC = 0x53444150u, PADSW_BYTES = 4096, MAX_ID = 256;
constexpr u32 OFF_MAGIC = 0, OFF_GEN = 4, OFF_HELD = 8, OFF_KBD_SRC = 796, OFF_CAB = 1068;
// cab[]: the boot menu's buttons by name (a multi-game card's menu reads them)
enum { CAB_LEFT, CAB_RIGHT, CAB_START, CAB_ACTION, CAB_SELECT, CAB_PLUS, CAB_MINUS, CAB_BACK };

struct Input {
    u8* shm = nullptr;
    std::vector<u8> ids[kNumKeyActions];
    unsigned vk[kNumKeyActions];
    bool down[kNumKeyActions] = {}, latched[kNumKeyActions] = {};
    std::mutex mu;

    bool active(int a) const { return kKeyActions[a].toggle ? latched[a] : down[a]; }

    void publish(char src) {
        u8* held = shm + OFF_HELD;
        u8 h[MAX_ID] = {};
        u8 cab[8] = {};
        for (int a = 0; a < kNumKeyActions; a++) {
            if (!active(a)) continue;
            for (u8 id : ids[a]) h[id] = 1;
            const std::string n = kKeyActions[a].name;
            const int c = n == "flipper_left" ? CAB_LEFT : n == "flipper_right" ? CAB_RIGHT : n == "start" ? CAB_START
                        : n == "action" ? CAB_ACTION : n == "service_select" ? CAB_SELECT : n == "service_plus" ? CAB_PLUS
                        : n == "service_minus" ? CAB_MINUS : n == "service_back" ? CAB_BACK : -1;
            if (c >= 0) cab[c] = 1;
        }
        memcpy(held, h, MAX_ID);
        memcpy(shm + OFF_CAB, cab, 8);
        *reinterpret_cast<volatile u32*>(shm + OFF_KBD_SRC) = u32(src);
        MemoryBarrier();  // the bytes before the generation that announces them
        ++*reinterpret_cast<volatile u32*>(shm + OFF_GEN);
    }
};
Input* g_in = nullptr;

int action_index(const std::string& name) {
    for (int a = 0; a < kNumKeyActions; a++)
        if (name == kKeyActions[a].name) return a;
    return -1;
}

// "a=1,b=2" -> pairs
std::vector<std::pair<std::string, std::string>> split_spec(const std::string& s) {
    std::vector<std::pair<std::string, std::string>> out;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = s.find(',', i);
        if (j == std::string::npos) j = s.size();
        const std::string item = s.substr(i, j - i);
        const size_t eq = item.find('=');
        if (eq != std::string::npos) out.push_back({item.substr(0, eq), item.substr(eq + 1)});
        i = j + 1;
    }
    return out;
}
}  // namespace

// switches: "start=36,trough=66-71,..." (ids from the title's own switch list;
// several with '+', a range with '-'); keys: "start=0x31,..." (virtual-key
// codes; missing ones take keys.h's defaults, 0 unbinds).
bool start_input(const std::wstring& padsw_path, const std::string& switches, const std::string& keys) {
    auto* in = new Input();
    for (int a = 0; a < kNumKeyActions; a++) in->vk[a] = kKeyActions[a].vk;
    int bound = 0;
    for (auto& [name, val] : split_spec(switches)) {
        const int a = action_index(name);
        if (a < 0) { logf("[input] unknown function '%s' in the switch list\n", name.c_str()); continue; }
        size_t i = 0;
        while (i < val.size()) {
            size_t j = val.find('+', i);
            if (j == std::string::npos) j = val.size();
            const std::string part = val.substr(i, j - i);
            const size_t dash = part.find('-');
            const unsigned lo = unsigned(strtoul(part.c_str(), nullptr, 0));
            const unsigned hi = dash == std::string::npos ? lo : unsigned(strtoul(part.c_str() + dash + 1, nullptr, 0));
            for (unsigned id = lo; id <= hi && id < MAX_ID; id++)
                if (id) in->ids[a].push_back(u8(id));
            i = j + 1;
        }
        if (!in->ids[a].empty()) bound++;
    }
    for (auto& [name, val] : split_spec(keys)) {
        const int a = action_index(name);
        if (a >= 0) in->vk[a] = unsigned(strtoul(val.c_str(), nullptr, 0));
    }
    for (int a = 0; a < kNumKeyActions; a++) in->latched[a] = kKeyActions[a].on_at_start;

    HANDLE f = CreateFileW(padsw_path.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        logf("[input] cannot create the switch block (%lu)\n", GetLastError());
        return false;
    }
    LARGE_INTEGER sz;
    sz.QuadPart = PADSW_BYTES;
    SetFilePointerEx(f, sz, nullptr, FILE_BEGIN);
    SetEndOfFile(f);
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READWRITE, 0, 0, nullptr);
    void* v = m ? MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 0) : nullptr;
    if (m) CloseHandle(m);
    CloseHandle(f);
    if (!v) {
        logf("[input] cannot map the switch block (%lu)\n", GetLastError());
        return false;
    }
    in->shm = static_cast<u8*>(v);
    memset(in->shm, 0, PADSW_BYTES);
    in->publish('w');  // the machine at rest: 48 V closed, trough full; gen becomes 1
    MemoryBarrier();
    *reinterpret_cast<volatile u32*>(in->shm + OFF_MAGIC) = PADSW_MAGIC;
    g_in = in;
    logf("[input] keyboard: %d cabinet function(s) mapped to switches\n", bound);
    return true;
}

// The key that presses a cabinet function ("service_plus"), or 0: none bound,
// or the title has no switch for it (the screen's guide names the keys)
unsigned input_vk(const char* action) {
    Input* in = g_in;
    const int a = action_index(action);
    if (!in || a < 0 || in->ids[a].empty()) return 0;
    return in->vk[a];
}

// From the screen window's thread. Returns true if the key is a cabinet key.
bool input_key(unsigned vk, bool down) {
    Input* in = g_in;
    if (!in || !vk) return false;
    std::lock_guard lk(in->mu);
    bool hit = false, changed = false;
    for (int a = 0; a < kNumKeyActions; a++) {
        if (in->vk[a] != vk || in->ids[a].empty()) continue;
        hit = true;
        if (kKeyActions[a].toggle) {
            if (down) {
                in->latched[a] = !in->latched[a];
                changed = true;
                logf("[input] %s %s\n", kKeyActions[a].name, in->latched[a] ? "on" : "off");
            }
        } else if (in->down[a] != down) {
            in->down[a] = down;
            changed = true;
            if (g_verbose) logf("[input] %s %s\n", kKeyActions[a].name, down ? "pressed" : "released");
        }
    }
    if (changed) in->publish('k');
    return hit;
}

// The window lost the keyboard: a key released elsewhere would never be seen,
// so let go of every momentary button (never leave a flipper held).
void input_release_all() {
    Input* in = g_in;
    if (!in) return;
    std::lock_guard lk(in->mu);
    bool changed = false;
    for (int a = 0; a < kNumKeyActions; a++)
        if (in->down[a]) { in->down[a] = false; changed = true; }
    if (changed) in->publish('k');
}

}  // namespace unspike
