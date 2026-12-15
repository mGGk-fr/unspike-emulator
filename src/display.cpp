// display.cpp - the emulator's screen: replays the game's GL command stream in
// a Windows window.
//
// The guest's libGLESv2 is spike2-vpx's glbridge.c: it renders nothing and
// serialises every GL call into a shared ring (padgl.h). This module is the
// other end of that ring, a Windows port of the replay core of spike2-vpx's
// padglhost.c (MIT, (c) A. J. Bergh; after D. Vanderburgh's
// pinball-asset-decryptor). The wire format is unchanged, so the same guest
// library works against padglhost under WSL and against this.
//
// The ring is a file of the writable layer (/dev/shm/padgl) that the guest
// maps MAP_SHARED: the memory manager turns that into a real file view, so the
// guest and this thread share the same pages.
//
// GLES 3 comes from ANGLE (libEGL.dll / libGLESv2.dll next to the executable,
// on Direct3D 11). The game's own `#version 300 es` shaders are forwarded
// verbatim, as padglhost does.
#include <windows.h>
#include <windowsx.h>

#include <psapi.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "keys.h"
#include "perf.h"
#include "unspike.h"
#include "version.h"

namespace unspike {
bool g_display_noactivate = false;  // --no-activate: the window opens without the keyboard
bool g_display_splash = false;      // --splash: Powered by UnSpike, then fade into game frames
std::wstring g_display_state;       // <upper>\unspike\screen.ini: the window's place, the guide shown or not
std::wstring g_display_title;       // --title: the game, at the top of the guide
std::wstring g_display_shot;        // --shot <file.bmp>: one frame at the game's size, stats panel on, guide off
double g_display_shot_at = 60;      // --shot-at <s>: that long after the screen opened
std::wstring g_display_ctl;         // --shot-ctl <dir>: driven by <dir>\cmd.txt (press / shot), for tools
std::string g_display_press;        // --shot-press <action>@<s>,...: cabinet keys pressed, timed like --shot-at
bool input_key(unsigned vk, bool down);
void input_release_all();
unsigned input_vk(const char* action);
const u8* video_ring();  // video.cpp
u64 video_ring_bytes();
namespace {
// ---------------------------------------------------------------- wire format
// (padgl.h, version 3)
constexpr u32 PADGL_MAGIC = 0x4c477061u, PADGL_VERSION = 3, PADGL_HDR_BYTES = 4096;
struct PadglHdr {
    u32 magic, version, ring_bytes, guest_alive;
    volatile u64 head, tail, frame_seq, frame_ack;
    u32 fb_w, fb_h, host_ready, host_error;
};
enum : u32 {
    OP_NOP = 0, OP_SWAP, OP_VIEWPORT, OP_CLEARCOLOR, OP_CLEAR, OP_ENABLE, OP_DISABLE, OP_BLENDFUNC,
    OP_BLENDFUNCSEP, OP_BLENDEQ, OP_BLENDEQSEP, OP_SCISSOR,
    OP_GENTEX, OP_BINDTEX, OP_ACTIVETEX, OP_TEXIMAGE, OP_TEXSUBIMAGE, OP_TEXCOMPRESSED, OP_TEXPARAM, OP_DELTEX,
    OP_GENBUF, OP_BINDBUF, OP_BUFDATA, OP_BUFSUBDATA, OP_DELBUF,
    OP_GENVAO, OP_BINDVAO, OP_VERTEXATTRIB, OP_ENABLEATTRIB, OP_DISABLEATTRIB,
    OP_CREATESHADER, OP_SHADERSOURCE, OP_COMPILESHADER, OP_CREATEPROGRAM, OP_ATTACHSHADER, OP_BINDATTRIBLOC,
    OP_LINKPROGRAM, OP_USEPROGRAM, OP_UNIFORM, OP_REGUNIFORM,
    OP_GENFBO, OP_BINDFBO, OP_FBOTEX,
    OP_DRAWARRAYS, OP_DRAWELEMENTS, OP_REGATTRIB,
    OP_TEXDIRECT, OP_TARGET, OP_TEXCOMPRESSEDSUB, OP_MAX
};
enum { SRC_INLINE = 0, SRC_VIDSHM };
constexpr u32 VIV_I420 = 0x8FC5u, ATTR_TOKEN_BASE = 0x4000, ATTR_PER_PROG = 8;
enum { U1F = 0, U2F, U3F, U4F, U1I, U4FV, UM4FV };
constexpr u32 MAXNAME = 4096, MAXPROG = 128, MAXUNI = 32, MAXVAO = 1024, MAXFBO = 256;

// ------------------------------------------------------------------- EGL / GL
using EGLDisplay = void*; using EGLConfig = void*; using EGLContext = void*; using EGLSurface = void*;
using EGLint = int32_t;
struct Egl {
    EGLDisplay (*GetDisplay)(void*);
    unsigned (*Initialize)(EGLDisplay, EGLint*, EGLint*);
    unsigned (*BindAPI)(unsigned);
    unsigned (*ChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*);
    EGLSurface (*CreateWindowSurface)(EGLDisplay, EGLConfig, HWND, const EGLint*);
    EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*);
    unsigned (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    unsigned (*SwapBuffers)(EGLDisplay, EGLSurface);
    unsigned (*SwapInterval)(EGLDisplay, EGLint);
    EGLint (*GetError)();
} egl;

#define GL_FUNCS(X)                                                                                   \
    X(void, Viewport, (int, int, int, int)) X(void, Scissor, (int, int, int, int))                   \
    X(void, ClearColor, (float, float, float, float)) X(void, Clear, (unsigned))                     \
    X(void, Enable, (unsigned)) X(void, Disable, (unsigned)) X(unsigned char, IsEnabled, (unsigned)) \
    X(void, BlendFunc, (unsigned, unsigned)) X(void, BlendFuncSeparate, (unsigned, unsigned, unsigned, unsigned)) \
    X(void, BlendEquation, (unsigned)) X(void, BlendEquationSeparate, (unsigned, unsigned))          \
    X(void, GenTextures, (int, unsigned*)) X(void, DeleteTextures, (int, const unsigned*))          \
    X(void, BindTexture, (unsigned, unsigned)) X(void, ActiveTexture, (unsigned))                    \
    X(void, TexImage2D, (unsigned, int, int, int, int, int, unsigned, unsigned, const void*))       \
    X(void, TexSubImage2D, (unsigned, int, int, int, int, int, unsigned, unsigned, const void*))    \
    X(void, CompressedTexImage2D, (unsigned, int, unsigned, int, int, int, int, const void*))       \
    X(void, CompressedTexSubImage2D, (unsigned, int, int, int, int, int, unsigned, int, const void*)) \
    X(void, TexParameteri, (unsigned, unsigned, int))                                                \
    X(void, GenBuffers, (int, unsigned*)) X(void, DeleteBuffers, (int, const unsigned*))            \
    X(void, BindBuffer, (unsigned, unsigned)) X(void, BufferData, (unsigned, intptr_t, const void*, unsigned)) \
    X(void, BufferSubData, (unsigned, intptr_t, intptr_t, const void*))                              \
    X(void, GenVertexArrays, (int, unsigned*)) X(void, BindVertexArray, (unsigned))                 \
    X(void, VertexAttribPointer, (unsigned, int, unsigned, unsigned char, int, const void*))        \
    X(void, EnableVertexAttribArray, (unsigned)) X(void, DisableVertexAttribArray, (unsigned))      \
    X(unsigned, CreateShader, (unsigned)) X(void, ShaderSource, (unsigned, int, const char* const*, const int*)) \
    X(void, CompileShader, (unsigned)) X(void, GetShaderiv, (unsigned, unsigned, int*))             \
    X(void, GetShaderInfoLog, (unsigned, int, int*, char*)) X(unsigned, CreateProgram, ())          \
    X(void, AttachShader, (unsigned, unsigned)) X(void, BindAttribLocation, (unsigned, unsigned, const char*)) \
    X(void, LinkProgram, (unsigned)) X(void, GetProgramiv, (unsigned, unsigned, int*))              \
    X(void, GetProgramInfoLog, (unsigned, int, int*, char*)) X(void, UseProgram, (unsigned))        \
    X(int, GetUniformLocation, (unsigned, const char*)) X(int, GetAttribLocation, (unsigned, const char*)) \
    X(void, Uniform1f, (int, float)) X(void, Uniform1i, (int, int)) X(void, Uniform2f, (int, float, float)) \
    X(void, Uniform3f, (int, float, float, float)) X(void, Uniform4f, (int, float, float, float, float)) \
    X(void, Uniform4fv, (int, int, const float*)) X(void, UniformMatrix4fv, (int, int, unsigned char, const float*)) \
    X(void, GenFramebuffers, (int, unsigned*)) X(void, BindFramebuffer, (unsigned, unsigned))       \
    X(void, FramebufferTexture2D, (unsigned, unsigned, unsigned, unsigned, int))                     \
    X(unsigned, CheckFramebufferStatus, (unsigned))                                                  \
    X(void, DrawArrays, (unsigned, int, int)) X(void, DrawElements, (unsigned, int, unsigned, const void*)) \
    X(unsigned, GetError, ()) X(void, GetIntegerv, (unsigned, int*)) X(void, GetFloatv, (unsigned, float*)) \
    X(void, GetBooleanv, (unsigned, unsigned char*))                                                 \
    X(void, ColorMask, (unsigned char, unsigned char, unsigned char, unsigned char))                \
    X(void, BlitFramebuffer, (int, int, int, int, int, int, int, int, unsigned, unsigned))          \
    X(const unsigned char*, GetString, (unsigned)) X(void, PixelStorei, (unsigned, int))             \
    X(void, ReadPixels, (int, int, int, int, unsigned, unsigned, void*))                             \
    X(void, DeleteFramebuffers, (int, const unsigned*))

struct Gl {
#define X(ret, name, args) ret(__stdcall* name) args;
    GL_FUNCS(X)
#undef X
} gl;

bool load_gl(std::string& why) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir = exe;
    dir.resize(dir.find_last_of(L"\\/") + 1);
    HMODULE ge = LoadLibraryW((dir + L"libEGL.dll").c_str());
    HMODULE gs = LoadLibraryW((dir + L"libGLESv2.dll").c_str());
    if (!ge || !gs) {
        why = "libEGL.dll / libGLESv2.dll (ANGLE) not found next to unspike.exe";
        return false;
    }
#define E(field, name) egl.field = reinterpret_cast<decltype(egl.field)>(GetProcAddress(ge, name)); \
    if (!egl.field) { why = std::string("missing ") + name; return false; }
    E(GetDisplay, "eglGetDisplay") E(Initialize, "eglInitialize") E(BindAPI, "eglBindAPI")
    E(ChooseConfig, "eglChooseConfig") E(CreateWindowSurface, "eglCreateWindowSurface")
    E(CreateContext, "eglCreateContext") E(MakeCurrent, "eglMakeCurrent") E(SwapBuffers, "eglSwapBuffers")
    E(SwapInterval, "eglSwapInterval") E(GetError, "eglGetError")
#undef E
#define X(ret, name, args) gl.name = reinterpret_cast<decltype(gl.name)>(GetProcAddress(gs, "gl" #name)); \
    if (!gl.name) { why = "missing gl" #name; return false; }
    GL_FUNCS(X)
#undef X
    return true;
}

// BT.601 limited range, as the i.MX VPU output is decoded on the machine
void i420_to_rgba(const u8* src, u32 w, u32 h, std::vector<u8>& out) {
    out.resize(size_t(w) * h * 4);
    const u8* Y = src;
    const u8* U = src + size_t(w) * h;
    const u8* V = U + size_t(w / 2) * (h / 2);
    auto clamp = [](int v) { return u8(v < 0 ? 0 : v > 255 ? 255 : v); };
    for (u32 y = 0; y < h; y++) {
        u8* o = out.data() + size_t(y) * w * 4;
        for (u32 x = 0; x < w; x++) {
            const int c = 298 * (Y[size_t(y) * w + x] - 16);
            const int d = U[size_t(y / 2) * (w / 2) + x / 2] - 128;
            const int e = V[size_t(y / 2) * (w / 2) + x / 2] - 128;
            o[0] = clamp((c + 409 * e + 128) >> 8);
            o[1] = clamp((c - 100 * d - 208 * e + 128) >> 8);
            o[2] = clamp((c + 516 * d + 128) >> 8);
            o[3] = 255;
            o += 4;
        }
    }
}

// ------------------------------------------------------------------ S3TC (DXT)
// The machine's Vivante GPU takes DXT textures of any size; ANGLE (as D3D11)
// refuses a level whose width or height is not a multiple of 4 (518x660,
// 1954x836...), the texture stays empty, and GL ES samples an empty texture as
// opaque black - whole panels and backgrounds went black. Those textures are
// decoded here, once, and uploaded as RGBA at their exact size.
constexpr u32 DXT1_RGB = 0x83F0, DXT1_RGBA = 0x83F1, DXT3 = 0x83F2, DXT5 = 0x83F3;
bool is_dxt(u32 fmt) { return fmt >= DXT1_RGB && fmt <= DXT5; }
u32 dxt_bytes(u32 fmt, u32 w, u32 h) {
    return ((w + 3) / 4) * ((h + 3) / 4) * (fmt <= DXT1_RGBA ? 8 : 16);
}

// one 4x4 block into out (RGBA rows of `pitch` pixels), clipped to cw x ch
void dxt_block(u32 fmt, const u8* b, u8* out, u32 pitch, u32 cw, u32 ch) {
    u8 alpha[16];
    for (u8& a : alpha) a = 255;
    if (fmt == DXT3) {
        for (int i = 0; i < 16; i++) alpha[i] = u8(((b[i / 2] >> ((i & 1) * 4)) & 15) * 17);
        b += 8;
    } else if (fmt == DXT5) {
        u32 a[8] = {b[0], b[1]};
        if (a[0] > a[1]) for (int i = 1; i < 7; i++) a[i + 1] = ((7 - i) * a[0] + i * a[1]) / 7;
        else {
            for (int i = 1; i < 5; i++) a[i + 1] = ((5 - i) * a[0] + i * a[1]) / 5;
            a[6] = 0;
            a[7] = 255;
        }
        u64 bits = 0;
        for (int i = 0; i < 6; i++) bits |= u64(b[2 + i]) << (8 * i);
        for (int i = 0; i < 16; i++) alpha[i] = u8(a[(bits >> (3 * i)) & 7]);
        b += 8;
    }
    const u32 c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8;
    u8 pal[4][4];
    auto rgb = [](u32 c, u8* o) {
        o[0] = u8((c >> 11) * 255 / 31);
        o[1] = u8(((c >> 5) & 63) * 255 / 63);
        o[2] = u8((c & 31) * 255 / 31);
        o[3] = 255;
    };
    rgb(c0, pal[0]);
    rgb(c1, pal[1]);
    const bool four = c0 > c1 || fmt >= DXT3;
    for (int k = 0; k < 3; k++) {
        pal[2][k] = u8(four ? (2 * pal[0][k] + pal[1][k]) / 3 : (pal[0][k] + pal[1][k]) / 2);
        pal[3][k] = u8(four ? (pal[0][k] + 2 * pal[1][k]) / 3 : 0);
    }
    pal[2][3] = 255;
    pal[3][3] = (four || fmt == DXT1_RGB) ? 255 : 0;  // DXT1's transparent black
    const u32 idx = b[4] | b[5] << 8 | b[6] << 16 | u32(b[7]) << 24;
    for (u32 y = 0; y < ch; y++)
        for (u32 x = 0; x < cw; x++) {
            const int i = int(y * 4 + x);
            u8* o = out + (size_t(y) * pitch + x) * 4;
            memcpy(o, pal[(idx >> (2 * i)) & 3], 4);
            if (fmt >= DXT3) o[3] = alpha[i];
        }
}

// a whole w x h DXT image into RGBA; false if the data is short
bool dxt_decode(u32 fmt, const u8* src, u32 n, u32 w, u32 h, std::vector<u8>& out) {
    if (!is_dxt(fmt) || n < dxt_bytes(fmt, w, h)) return false;
    out.resize(size_t(w) * h * 4);
    const u32 bs = fmt <= DXT1_RGBA ? 8 : 16;
    for (u32 by = 0; by < h; by += 4)
        for (u32 bx = 0; bx < w; bx += 4, src += bs)
            dxt_block(fmt, src, out.data() + (size_t(by) * w + bx) * 4, w, std::min(4u, w - bx), std::min(4u, h - by));
    return true;
}

// ----------------------------------------------------------------------- HUD
// The stats panel in the screen's top-left corner: the game's frame rate and
// what OpenGL could sustain, host CPU, RAM.
// Drawn with GDI into a small bitmap twice a second, uploaded to a texture
// and blitted over each presented frame (no shader, no blending: an opaque
// panel). Hidden until F1; F1 toggles it.
std::atomic<bool> g_hud_on{false};

struct Hud {
    static constexpr int W = 330, H = 66;
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    u32* bits = nullptr;
    HFONT font = nullptr;
    unsigned tex = 0, fbo = 0;
    u64 t_last = 0, frames_last = 0, waited_last = 0;
    ULONGLONG cpu_last = 0;
    bool ready = false;
    std::vector<u32> rgba = std::vector<u32>(W * H);

    void init() {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = W;
        bi.bmiHeader.biHeight = -H;  // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        dc = CreateCompatibleDC(nullptr);
        bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits), nullptr, 0);
        SelectObject(dc, bmp);
        font = CreateFontW(-15, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, NONANTIALIASED_QUALITY,
                           FIXED_PITCH, L"Consolas");
        SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        int bound = 0, active = 0;
        gl.GetIntegerv(0x84E0, &active);
        gl.ActiveTexture(0x84C0);
        gl.GetIntegerv(0x8069, &bound);
        gl.GenTextures(1, &tex);
        gl.BindTexture(0x0DE1, tex);
        gl.TexImage2D(0x0DE1, 0, 0x1908, W, H, 0, 0x1908, 0x1401, nullptr);
        gl.TexParameteri(0x0DE1, 0x2801, 0x2600);  // NEAREST
        gl.TexParameteri(0x0DE1, 0x2800, 0x2600);
        gl.BindTexture(0x0DE1, unsigned(bound));
        gl.ActiveTexture(unsigned(active));
        gl.GenFramebuffers(1, &fbo);
        gl.BindFramebuffer(0x8D40, fbo);
        gl.FramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, tex, 0);
        ready = bits != nullptr;
    }

    static ULONGLONG ft(const FILETIME& f) { return ULONGLONG(f.dwHighDateTime) << 32 | f.dwLowDateTime; }

    // refresh the panel's numbers (twice a second); the caller restores GL state.
    // frames = the game's swaps (each is presented once: the screen never draws
    // a frame of its own, so game and OpenGL rates are the same number);
    // waited = time the screen thread spent waiting on the ring, so the rest is
    // the time OpenGL took to draw those frames: what it could sustain.
    void update(u64 now, u64 frames, u64 waited) {
        if (t_last && now - t_last < 500000000ULL) return;
        const double dt = t_last ? (now - t_last) / 1e9 : 0;
        FILETIME c, e, k, u;
        GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        const ULONGLONG cpu = ft(k) + ft(u);
        const double fps = dt > 0 ? (frames - frames_last) / dt : 0;
        const double busy = dt - (waited - waited_last) / 1e9;
        const double gl_fps = dt > 0 && busy > 1e-4 ? std::min((frames - frames_last) / busy, 9999.0) : 0;
        waited_last = waited;
        const double cores = dt > 0 ? (cpu - cpu_last) / 1e7 / dt : 0;
        static const DWORD ncpu = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        PROCESS_MEMORY_COUNTERS_EX pm{};
        pm.cb = sizeof pm;
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm);
        t_last = now;
        frames_last = frames;
        cpu_last = cpu;

        RECT r{0, 0, W, H};
        HBRUSH bg = CreateSolidBrush(RGB(16, 16, 24));
        FillRect(dc, &r, bg);
        DeleteObject(bg);
        wchar_t l1[64], l2[64], l3[64];
        swprintf(l1, 64, L"Game %4.1f fps   GL max %4.0f fps", fps, gl_fps);
        swprintf(l2, 64, L"CPU  %4.2f cores  %3.0f%%", cores, ncpu ? cores * 100.0 / ncpu : 0.0);
        // private = memory UnSpike committed (guest RAM, JIT, GL); the working set
        // also counts the card image's pages read through its file mapping
        swprintf(l3, 64, L"RAM  %.2f GB  (working set %.2f GB)", pm.PrivateUsage / 1073741824.0,
                 pm.WorkingSetSize / 1073741824.0);
        const COLORREF fc = fps >= 27 ? RGB(110, 240, 120) : fps >= 15 ? RGB(250, 210, 80) : RGB(250, 90, 80);
        SetTextColor(dc, fc);
        TextOutW(dc, 8, 4, l1, int(wcslen(l1)));
        SetTextColor(dc, RGB(230, 230, 230));
        TextOutW(dc, 8, 24, l2, int(wcslen(l2)));
        TextOutW(dc, 8, 44, l3, int(wcslen(l3)));
        GdiFlush();
        for (int i = 0; i < W * H; i++) {  // GDI's BGRx -> RGBA, opaque
            const u32 p = bits[i];
            rgba[i] = ((p >> 16) & 0xff) | (p & 0xff00) | ((p & 0xff) << 16) | 0xff000000u;
        }
        int bound = 0, active = 0, align = 0, rowlen = 0, unpack_buf = 0;
        gl.GetIntegerv(0x84E0, &active);      // ACTIVE_TEXTURE
        gl.ActiveTexture(0x84C0);             // TEXTURE0
        gl.GetIntegerv(0x8069, &bound);       // TEXTURE_BINDING_2D
        gl.GetIntegerv(0x0CF5, &align);       // UNPACK_ALIGNMENT (not changed: 4 suits RGBA)
        gl.GetIntegerv(0x0CF2, &rowlen);      // UNPACK_ROW_LENGTH
        gl.GetIntegerv(0x88EF, &unpack_buf);  // PIXEL_UNPACK_BUFFER_BINDING
        (void)align;
        if (unpack_buf) gl.BindBuffer(0x88EC, 0);
        if (rowlen) gl.PixelStorei(0x0CF2, 0);
        gl.BindTexture(0x0DE1, tex);
        gl.TexSubImage2D(0x0DE1, 0, 0, 0, W, H, 0x1908, 0x1401, rgba.data());
        gl.BindTexture(0x0DE1, unsigned(bound));
        if (rowlen) gl.PixelStorei(0x0CF2, rowlen);
        if (unpack_buf) gl.BindBuffer(0x88EC, unsigned(unpack_buf));
        gl.ActiveTexture(unsigned(active));
    }
};

// ------------------------------------------------------------- screen.ini
// Per machine (it lives in the NVRAM's folder: a factory-fresh machine starts
// over): where the window was and whether the guide is hidden. Written as soon
// as it changes, since the run always ends by being killed.
int state_get(const wchar_t* key, int def) {
    return g_display_state.empty() ? def : int(GetPrivateProfileIntW(L"screen", key, def, g_display_state.c_str()));
}
void state_set(const wchar_t* key, long v) {
    if (g_display_state.empty()) return;
    wchar_t b[24];
    swprintf(b, 24, L"%ld", v);
    WritePrivateProfileStringW(L"screen", key, b, g_display_state.c_str());
}

bool g_placed = false;  // the window is shown in its first place: changes from now on are the user's
HWND g_primary_wnd = nullptr;  // the backbox window: placement, F1, F2 and close apply to it alone
bool g_sizing = false;  // inside a drag or a resize (saved once, at the end)
bool g_zoomed = false;  // maximized, as last seen: WM_SIZE saves only when that changes

// the restored rectangle (workspace coordinates, as GetWindowPlacement gives it) and maximized or not
void save_placement(HWND h) {
    if (!g_placed || g_sizing || IsIconic(h)) return;
    WINDOWPLACEMENT wp{};
    wp.length = sizeof wp;
    if (!GetWindowPlacement(h, &wp)) return;
    const RECT& r = wp.rcNormalPosition;
    state_set(L"x", r.left);
    state_set(L"y", r.top);
    state_set(L"w", r.right - r.left);
    state_set(L"h", r.bottom - r.top);
    state_set(L"maximized", IsZoomed(h) ? 1 : 0);
}

// The saved place, if it is still on a monitor (one may have been unplugged
// since): restored rectangle set while the window is hidden; true if it is to
// open maximized.
bool restore_placement(HWND h) {
    const int w = state_get(L"w", 0), ht = state_get(L"h", 0);
    if (w < 160 || ht < 90) return false;
    WINDOWPLACEMENT wp{};
    wp.length = sizeof wp;
    GetWindowPlacement(h, &wp);
    wp.rcNormalPosition.left = state_get(L"x", 0);
    wp.rcNormalPosition.top = state_get(L"y", 0);
    wp.rcNormalPosition.right = wp.rcNormalPosition.left + w;
    wp.rcNormalPosition.bottom = wp.rcNormalPosition.top + ht;
    if (!MonitorFromRect(&wp.rcNormalPosition, MONITOR_DEFAULTTONULL)) return false;
    wp.showCmd = SW_HIDE;
    wp.flags = 0;
    SetWindowPlacement(h, &wp);
    return state_get(L"maximized", 0) != 0;
}

// ---------------------------------------------------------------------- guide
// A panel in the middle of the screen: how to move and resize it, the
// shortcuts, the service menu of a fresh machine, the volume. Shown until F2
// hides it (saved in screen.ini); F2 brings it back. Drawn with GDI into a
// bitmap the size the window calls for, uploaded once per size and blitted
// over each frame like the HUD.
std::atomic<bool> g_guide_on{true};

struct Guide {
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    u32* bits = nullptr;
    unsigned tex = 0, fbo = 0;
    int w = 0, h = 0;          // the bitmap
    int for_w = 0, for_h = 0;  // the window size it was made for
    bool ok = false;           // a bitmap for that size is in the texture
    enum Kind { TITLE, SUB, HEAD, BODY, FOOT };
    struct Line { Kind k; std::wstring t; };

    static std::wstring key(const char* action) {
        const unsigned vk = input_vk(action);
        if (!vk) return L"";
        wchar_t n[64];
        key_name(vk, n, 64);
        return n;
    }
    static std::vector<Line> content() {
        std::vector<Line> l;
        l.push_back({TITLE, g_display_title.empty() ? std::wstring(L"UnSpike") : g_display_title});
        l.push_back({SUB, g_display_noactivate ? L"Visual Pinball table  \x00B7  quick guide" : L"Test run  \x00B7  quick guide"});
        l.push_back({HEAD, L"This screen"});
        l.push_back({BODY, L"Drag anywhere to move it, drag an edge or a corner to resize it, double-click to maximize "
                           L"or restore it. Its place and size are remembered for this game."});
        l.push_back({HEAD, L"Shortcuts"});
        l.push_back({BODY, L"F1:  performance stats (frame rate, CPU, memory)"});
        l.push_back({BODY, L"F2:  show or hide this guide"});
        if (g_display_noactivate)
            l.push_back({BODY, L"Click this screen first: until then the keyboard stays with the table."});
        else
            l.push_back({BODY, L"Esc:  stop the game"});
        const std::wstring sel = key("service_select"), back = key("service_back"), minus = key("service_minus"),
                           plus = key("service_plus");
        if (!sel.empty() && !back.empty() && !minus.empty() && !plus.empty()) {
            l.push_back({HEAD, L"First start of a machine"});
            l.push_back({BODY, L"A new machine (empty NVRAM) can stop in Stern's service menu. Move with " + minus +
                                   L" and " + plus + L", open or confirm with " + sel + L", go back with " + back +
                                   L". The cabinet keys can be changed in the launcher (Config, Cabinet keys)."});
            l.push_back({HEAD, L"Volume"});
            l.push_back({BODY, L"Outside the service menu, " + minus + L" lowers and " + plus +
                                   L" raises the volume. The game keeps it in its NVRAM."});
        }
        l.push_back({FOOT, L"Press F2 to hide this guide."});
        return l;
    }

    // (re)draw the bitmap and the texture for a window of ww x wh; false: too small
    bool render(int ww, int wh) {
        for_w = ww;
        for_h = wh;
        const int pw = std::min(ww - 16, std::max(420, ww * 62 / 100));
        if (pw < 240 || wh < 160) return false;
        if (!dc) dc = CreateCompatibleDC(nullptr);
        const std::vector<Line> lines = content();
        HFONT f[5] = {};
        int fh = std::clamp(wh / 36, 11, 24), pad = 0, total = 0;
        auto make = [&](int px) {
            for (HFONT& x : f) if (x) DeleteObject(x);
            auto mk = [](int px, int wt) {
                return CreateFontW(-px, 0, 0, 0, wt, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            };
            f[TITLE] = mk(px * 3 / 2, FW_BOLD);
            f[SUB] = mk(px, FW_NORMAL);
            f[HEAD] = mk(px * 11 / 10, FW_SEMIBOLD);
            f[BODY] = mk(px, FW_NORMAL);
            f[FOOT] = mk(px, FW_BOLD);
        };
        auto gap = [&](Kind k) { return k == HEAD ? fh * 3 / 4 : k == FOOT ? fh : fh / 5; };
        for (int tries = 0; tries < 6; tries++) {  // smaller type until it fits the window's height
            make(fh);
            pad = fh * 5 / 4;
            total = 0;
            for (size_t i = 0; i < lines.size(); i++) {
                SelectObject(dc, f[lines[i].k]);
                RECT r{0, 0, pw - 2 * pad, 0};
                DrawTextW(dc, lines[i].t.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
                total += (i ? gap(lines[i].k) : 0) + r.bottom;
            }
            if (total + 2 * pad <= wh - 16 || fh <= 9) break;
            fh = fh * 85 / 100;
        }
        const int ph = std::min(wh - 16, total + 2 * pad);
        if (pw != w || ph != h || !bmp) {
            if (bmp) DeleteObject(bmp);
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof bi.bmiHeader;
            bi.bmiHeader.biWidth = pw;
            bi.bmiHeader.biHeight = -ph;  // top-down
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits), nullptr, 0);
            if (!bmp) { for (HFONT& x : f) DeleteObject(x); return false; }
            SelectObject(dc, bmp);
            w = pw;
            h = ph;
        }
        RECT all{0, 0, w, h};
        HBRUSH bg = CreateSolidBrush(RGB(16, 16, 24)), edge = CreateSolidBrush(RGB(90, 150, 230));
        FillRect(dc, &all, bg);
        FrameRect(dc, &all, edge);
        DeleteObject(bg);
        DeleteObject(edge);
        SetBkMode(dc, TRANSPARENT);
        int y = pad;
        for (size_t i = 0; i < lines.size(); i++) {
            const Line& ln = lines[i];
            if (i) y += gap(ln.k);
            SelectObject(dc, f[ln.k]);
            SetTextColor(dc, ln.k == TITLE ? RGB(255, 255, 255) : ln.k == SUB ? RGB(150, 160, 180)
                           : ln.k == HEAD ? RGB(110, 180, 250) : ln.k == FOOT ? RGB(250, 210, 80) : RGB(230, 230, 230));
            RECT r{pad, y, w - pad, h};
            y += DrawTextW(dc, ln.t.c_str(), -1, &r, DT_WORDBREAK | DT_NOPREFIX);
        }
        GdiFlush();
        for (HFONT& x : f) DeleteObject(x);
        std::vector<u32> rgba(size_t(w) * h);
        for (size_t i = 0; i < rgba.size(); i++) {  // GDI's BGRx -> RGBA, opaque
            const u32 p = bits[i];
            rgba[i] = ((p >> 16) & 0xff) | (p & 0xff00) | ((p & 0xff) << 16) | 0xff000000u;
        }
        int bound = 0, active = 0, rowlen = 0, unpack_buf = 0;
        gl.GetIntegerv(0x84E0, &active);      // ACTIVE_TEXTURE
        gl.ActiveTexture(0x84C0);             // TEXTURE0
        gl.GetIntegerv(0x8069, &bound);       // TEXTURE_BINDING_2D
        gl.GetIntegerv(0x0CF2, &rowlen);      // UNPACK_ROW_LENGTH
        gl.GetIntegerv(0x88EF, &unpack_buf);  // PIXEL_UNPACK_BUFFER_BINDING
        if (unpack_buf) gl.BindBuffer(0x88EC, 0);
        if (rowlen) gl.PixelStorei(0x0CF2, 0);
        if (!tex) gl.GenTextures(1, &tex);
        gl.BindTexture(0x0DE1, tex);
        gl.TexImage2D(0x0DE1, 0, 0x1908, w, h, 0, 0x1908, 0x1401, rgba.data());
        gl.TexParameteri(0x0DE1, 0x2801, 0x2600);  // NEAREST: blitted 1:1
        gl.TexParameteri(0x0DE1, 0x2800, 0x2600);
        gl.BindTexture(0x0DE1, unsigned(bound));
        if (rowlen) gl.PixelStorei(0x0CF2, rowlen);
        if (unpack_buf) gl.BindBuffer(0x88EC, unsigned(unpack_buf));
        gl.ActiveTexture(unsigned(active));
        if (!fbo) gl.GenFramebuffers(1, &fbo);
        gl.BindFramebuffer(0x8D40, fbo);
        gl.FramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, tex, 0);
        return true;
    }
};

// ----------------------------------------------------------- splash ("Powered by")
// Brief hold, then a fade over the live game frames. The GL ring is drained the
// whole time so emulation runs in the background under the splash.
constexpr u64 SPLASH_HOLD_NS = 1000000000ULL;  // fully opaque
constexpr u64 SPLASH_FADE_NS = 800000000ULL;   // fade out over the game
constexpr int SPLASH_LOGO_ID = 101;            // unspike.rc RCDATA

bool load_png_resource(int id, std::vector<u32>& rgba, int& w, int& h) {
    HMODULE inst = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(inst, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));  // RT_RCDATA
    if (!res) return false;
    HGLOBAL hg = LoadResource(inst, res);
    void* data = hg ? LockResource(hg) : nullptr;
    const DWORD nbytes = SizeofResource(inst, res);
    if (!data || !nbytes) return false;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
        return false;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;
    if (SUCCEEDED(factory->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromMemory(static_cast<BYTE*>(data), nbytes)) &&
        SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(factory->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
                                   WICBitmapPaletteTypeCustom))) {
        UINT cw = 0, ch = 0;
        if (SUCCEEDED(conv->GetSize(&cw, &ch)) && cw && ch) {
            rgba.resize(size_t(cw) * ch);
            if (SUCCEEDED(conv->CopyPixels(nullptr, cw * 4, UINT(rgba.size() * 4),
                                           reinterpret_cast<BYTE*>(rgba.data())))) {
                w = int(cw);
                h = int(ch);
                ok = true;
            }
        }
    }
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (stream) stream->Release();
    factory->Release();
    return ok;
}

struct Splash {
    int W = 0, H = 0;
    unsigned tex = 0, fbo = 0, prog = 0, vao = 0, vbo = 0;
    int loc_tex = -1, loc_alpha = -1;
    bool ready = false;

    static unsigned compile(unsigned type, const char* src) {
        unsigned s = gl.CreateShader(type);
        gl.ShaderSource(s, 1, &src, nullptr);
        gl.CompileShader(s);
        int ok = 0;
        gl.GetShaderiv(s, 0x8B81, &ok);  // COMPILE_STATUS
        if (!ok) {
            char log[256];
            gl.GetShaderInfoLog(s, 256, nullptr, log);
            logf("[display] splash shader: %s\n", log);
        }
        return s;
    }

    bool init_fade_prog() {
        static const char* vs =
            "#version 300 es\n"
            "layout(location=0) in vec2 a_pos;\n"
            "layout(location=1) in vec2 a_uv;\n"
            "out vec2 v_uv;\n"
            "void main(){ v_uv=a_uv; gl_Position=vec4(a_pos,0.0,1.0); }\n";
        static const char* fs =
            "#version 300 es\n"
            "precision mediump float;\n"
            "in vec2 v_uv;\n"
            "uniform sampler2D u_tex;\n"
            "uniform float u_alpha;\n"
            "out vec4 o;\n"
            "void main(){ vec4 c=texture(u_tex,v_uv); o=vec4(c.rgb,c.a*u_alpha); }\n";
        unsigned v = compile(0x8B31, vs), f = compile(0x8B30, fs);  // VERTEX, FRAGMENT
        prog = gl.CreateProgram();
        gl.AttachShader(prog, v);
        gl.AttachShader(prog, f);
        gl.BindAttribLocation(prog, 0, "a_pos");
        gl.BindAttribLocation(prog, 1, "a_uv");
        gl.LinkProgram(prog);
        int ok = 0;
        gl.GetProgramiv(prog, 0x8B82, &ok);  // LINK_STATUS
        if (!ok) {
            char log[256];
            gl.GetProgramInfoLog(prog, 256, nullptr, log);
            logf("[display] splash program: %s\n", log);
            return false;
        }
        loc_tex = gl.GetUniformLocation(prog, "u_tex");
        loc_alpha = gl.GetUniformLocation(prog, "u_alpha");
        gl.GenVertexArrays(1, &vao);
        gl.GenBuffers(1, &vbo);
        gl.BindVertexArray(vao);
        gl.BindBuffer(0x8892, vbo);  // ARRAY_BUFFER
        gl.BufferData(0x8892, 4 * 4 * sizeof(float), nullptr, 0x88E8);  // DYNAMIC_DRAW
        gl.VertexAttribPointer(0, 2, 0x1406, 0, 16, nullptr);
        gl.EnableVertexAttribArray(0);
        gl.VertexAttribPointer(1, 2, 0x1406, 0, 16, reinterpret_cast<void*>(8));
        gl.EnableVertexAttribArray(1);
        gl.BindVertexArray(0);
        gl.BindBuffer(0x8892, 0);
        return true;
    }

    bool init(int fb_w, int fb_h) {
        W = fb_w > 0 ? fb_w : 1360;
        H = fb_h > 0 ? fb_h : 768;
        std::vector<u32> logo;
        int lw = 0, lh = 0;
        const bool have_logo = load_png_resource(SPLASH_LOGO_ID, logo, lw, lh);

        std::vector<u32> rgba(size_t(W) * H, 0xff000000u);  // opaque black
        // "Powered by" via GDI into a small strip, then composite
        const int text_h = std::max(28, H / 18);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = W;
        bi.bmiHeader.biHeight = -text_h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        u32* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits), nullptr, 0);
        HFONT font = CreateFontW(-text_h * 3 / 4, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        if (dc && bmp && bits && font) {
            SelectObject(dc, bmp);
            SelectObject(dc, font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(220, 220, 220));
            RECT tr{0, 0, W, text_h};
            FillRect(dc, &tr, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            DrawTextW(dc, L"Powered by", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            GdiFlush();
            const int text_y = H * 22 / 100;
            for (int y = 0; y < text_h; y++) {
                for (int x = 0; x < W; x++) {
                    const u32 p = bits[y * W + x];
                    if ((p & 0x00ffffff) == 0) continue;  // keep black
                    rgba[size_t(text_y + y) * W + x] =
                        ((p >> 16) & 0xff) | (p & 0xff00) | ((p & 0xff) << 16) | 0xff000000u;
                }
            }
        }
        if (font) DeleteObject(font);
        if (bmp) DeleteObject(bmp);
        if (dc) DeleteDC(dc);

        if (have_logo && lw > 0 && lh > 0) {
            // fit the logo under the tagline, letterboxed into ~half the height
            const int max_w = W * 55 / 100, max_h = H * 48 / 100;
            int dw = max_w, dh = int(s64(max_w) * lh / lw);
            if (dh > max_h) { dh = max_h; dw = int(s64(max_h) * lw / lh); }
            const int dx = (W - dw) / 2, dy = H * 22 / 100 + text_h + H * 4 / 100;
            for (int y = 0; y < dh; y++) {
                const int sy = y * lh / dh;
                for (int x = 0; x < dw; x++) {
                    const int sx = x * lw / dw;
                    const u32 p = logo[size_t(sy) * lw + sx];
                    // skip near-black logo pixels so the canvas stays flat black
                    const u32 r = p & 0xff, g = (p >> 8) & 0xff, b = (p >> 16) & 0xff, a = (p >> 24) & 0xff;
                    if (a < 16 || (r + g + b) < 24) continue;
                    rgba[size_t(dy + y) * W + (dx + x)] = p;
                }
            }
        }

        int bound = 0, active = 0;
        gl.GetIntegerv(0x84E0, &active);
        gl.ActiveTexture(0x84C0);
        gl.GetIntegerv(0x8069, &bound);
        gl.GenTextures(1, &tex);
        gl.BindTexture(0x0DE1, tex);
        gl.TexImage2D(0x0DE1, 0, 0x1908, W, H, 0, 0x1908, 0x1401, rgba.data());
        gl.TexParameteri(0x0DE1, 0x2801, 0x2601);
        gl.TexParameteri(0x0DE1, 0x2800, 0x2601);
        gl.BindTexture(0x0DE1, unsigned(bound));
        gl.ActiveTexture(unsigned(active));
        gl.GenFramebuffers(1, &fbo);
        gl.BindFramebuffer(0x8D40, fbo);
        gl.FramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, tex, 0);
        if (!init_fade_prog()) return false;
        ready = true;
        return true;
    }

    // alpha 1 = opaque splash; during fade (<1) the game FBO is drawn underneath
    void draw(HWND wnd, EGLDisplay dpy, EGLSurface surf, float alpha, unsigned game_fbo, int game_w, int game_h) {
        if (!ready || alpha <= 0.f) return;
        RECT rc;
        GetClientRect(wnd, &rc);
        const int ww = rc.right, wh = rc.bottom;
        if (ww <= 0 || wh <= 0) return;

        auto letterbox = [](int ww, int wh, int iw, int ih, int& dx, int& dy, int& dw, int& dh) {
            dw = ww;
            dh = int(s64(ww) * ih / iw);
            if (dh > wh) { dh = wh; dw = int(s64(wh) * iw / ih); }
            dx = (ww - dw) / 2;
            dy = (wh - dh) / 2;
        };
        int gdx = 0, gdy = 0, gdw = 0, gdh = 0, sdx = 0, sdy = 0, sdw = 0, sdh = 0;
        letterbox(ww, wh, game_w, game_h, gdx, gdy, gdw, gdh);
        letterbox(ww, wh, W, H, sdx, sdy, sdw, sdh);

        float cc[4];
        unsigned char cm[4];
        gl.GetFloatv(0x0C22, cc);
        gl.GetBooleanv(0x0C23, cm);
        const bool scis = gl.IsEnabled(0x0C11);
        const bool blend = gl.IsEnabled(0x0BE2);
        int prev_prog = 0, prev_vao = 0, prev_buf = 0, prev_active = 0, prev_tex = 0, prev_vp[4] = {};
        gl.GetIntegerv(0x8B8D, &prev_prog);   // CURRENT_PROGRAM
        gl.GetIntegerv(0x85B5, &prev_vao);    // VERTEX_ARRAY_BINDING
        gl.GetIntegerv(0x8894, &prev_buf);    // ARRAY_BUFFER_BINDING
        gl.GetIntegerv(0x84E0, &prev_active); // ACTIVE_TEXTURE
        gl.ActiveTexture(0x84C0);
        gl.GetIntegerv(0x8069, &prev_tex);    // TEXTURE_BINDING_2D
        gl.GetIntegerv(0x0BA2, prev_vp);      // VIEWPORT
        if (scis) gl.Disable(0x0C11);
        gl.ColorMask(1, 1, 1, 1);
        gl.BindFramebuffer(0x8D40, 0);
        gl.ClearColor(0, 0, 0, 1);
        gl.Clear(0x4000);

        // live game under the fade (emulation already ran into fbo_screen)
        if (alpha < 0.999f && game_fbo) {
            gl.BindFramebuffer(0x8CA8, game_fbo);
            gl.BlitFramebuffer(0, 0, game_w, game_h, gdx, gdy, gdx + gdw, gdy + gdh, 0x4000, 0x2601);
        }

        if (alpha >= 0.999f) {
            gl.BindFramebuffer(0x8CA8, fbo);
            gl.BlitFramebuffer(0, 0, W, H, sdx, sdy + sdh, sdx + sdw, sdy, 0x4000, 0x2601);
        } else {
            // textured quad with alpha; TexImage first row is GL t=0 (bottom), so flip V
            const float x0 = 2.f * sdx / ww - 1.f, x1 = 2.f * (sdx + sdw) / ww - 1.f;
            const float y0 = 2.f * sdy / wh - 1.f, y1 = 2.f * (sdy + sdh) / wh - 1.f;
            const float verts[] = {
                x0, y0, 0.f, 1.f, x1, y0, 1.f, 1.f, x0, y1, 0.f, 0.f, x1, y1, 1.f, 0.f,
            };
            gl.Viewport(0, 0, ww, wh);
            gl.Enable(0x0BE2);  // BLEND
            gl.BlendFunc(0x0302, 0x0303);  // SRC_ALPHA, ONE_MINUS_SRC_ALPHA
            gl.UseProgram(prog);
            gl.Uniform1i(loc_tex, 0);
            gl.Uniform1f(loc_alpha, alpha);
            gl.ActiveTexture(0x84C0);
            gl.BindTexture(0x0DE1, tex);
            gl.BindVertexArray(vao);
            gl.BindBuffer(0x8892, vbo);
            gl.BufferData(0x8892, sizeof verts, verts, 0x88E8);
            gl.DrawArrays(0x0005, 0, 4);  // TRIANGLE_STRIP
            if (!blend) gl.Disable(0x0BE2);
            gl.UseProgram(unsigned(prev_prog));
            gl.BindVertexArray(unsigned(prev_vao));
            gl.BindBuffer(0x8892, unsigned(prev_buf));
            gl.BindTexture(0x0DE1, unsigned(prev_tex));
            gl.ActiveTexture(unsigned(prev_active));
            gl.Viewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
        }

        egl.SwapBuffers(dpy, surf);
        gl.ClearColor(cc[0], cc[1], cc[2], cc[3]);
        gl.ColorMask(cm[0], cm[1], cm[2], cm[3]);
        if (scis) gl.Enable(0x0C11);
    }
};

// ------------------------------------------------------------------ renderer
struct Renderer {
    PadglHdr* hdr = nullptr;
    u8* ring = nullptr;
    u32 ring_bytes = 0;
    int fb_w, fb_h;
    HWND wnd = nullptr;
    EGLDisplay dpy = nullptr;
    EGLConfig cfg = nullptr;
    EGLContext ctx = nullptr;
    EGLSurface surf = nullptr;
    HWND wnd2 = nullptr;          // SPIKE display 2, the playfield panel
    EGLSurface surf2 = nullptr;
    bool closing = false;

    // guest name -> host object
    std::vector<unsigned> map_tex = std::vector<unsigned>(MAXNAME), map_buf = std::vector<unsigned>(MAXNAME),
                          map_obj = std::vector<unsigned>(MAXNAME), map_vao = std::vector<unsigned>(MAXVAO),
                          map_fbo = std::vector<unsigned>(MAXFBO);
    std::vector<std::string> shader_src = std::vector<std::string>(MAXNAME);
    int uni_loc[MAXPROG][MAXUNI];
    char uni_name[MAXPROG][MAXUNI][40] = {};
    int attr_loc[MAXPROG][ATTR_PER_PROG];
    std::vector<u16> min_filter = std::vector<u16>(MAXNAME);
    std::vector<u8> tex_stored = std::vector<u8>(MAXNAME);
    std::vector<u8> tex_mips = std::vector<u8>(MAXNAME);  // a level above 0 was uploaded
    std::vector<u8> tex_said = std::vector<u8>(MAXNAME);
    std::vector<u8> tex_rgba = std::vector<u8>(MAXNAME);  // a DXT texture kept as decoded RGBA
    int rgba_said = 0;
    u64 swaps = 0, trace_at = getenv("UNSPIKE_GL_TRACE_AT") ? _strtoui64(getenv("UNSPIKE_GL_TRACE_AT"), nullptr, 0) : 0;
    int trace_left = 0;
    std::vector<u16> vao_on = std::vector<u16>(MAXVAO), vao_backed = std::vector<u16>(MAXVAO);
    std::vector<u8> vao_elem = std::vector<u8>(MAXVAO);
    u32 cur_vao = 0, cur_tex = 0, cur_guest_fbo = 0, cur_array_buf = 0;
    int cur_tgt = 0;
    unsigned fbo_screen = 0, tex_screen = 0, fbo_screen2 = 0, tex_screen2 = 0;
    u64 frames = 0, unknown_ops = 0, skipped_draws = 0;
    u64 waited_ns = 0;  // the screen thread idle, waiting on the ring (the HUD's GL capacity)
    u64 shot_at = 0;    // --shot: when; 0 = none or done
    std::wstring shot_file;  // the next screenshot (--shot, or a shot of --shot-ctl)
    u64 ctl_next = 0;        // --shot-ctl: next look at cmd.txt

    // --shot-ctl: each line of <dir>\cmd.txt, read then deleted:
    //   press <function> [ms]   a cabinet key, held ms (150)
    //   shot <name>             the next frame, as <dir>\<name>.bmp
    void poll_ctl() {
        const u64 now = mono_ns();
        if (g_display_ctl.empty() || now < ctl_next) return;
        ctl_next = now + 100000000ULL;
        const std::wstring path = g_display_ctl + L"\\cmd.txt";
        FILE* f = _wfopen(path.c_str(), L"rb");
        if (!f) return;
        std::string text;
        char b[512];
        for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) text.append(b, n);
        fclose(f);
        DeleteFileW(path.c_str());
        size_t i = 0;
        while (i < text.size()) {
            size_t j = text.find('\n', i);
            if (j == std::string::npos) j = text.size();
            std::string line = text.substr(i, j - i);
            i = j + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            char verb[16] = {}, arg[64] = {};
            int ms = 150;
            if (sscanf(line.c_str(), "%15s %63s %d", verb, arg, &ms) < 2) continue;
            if (!strcmp(verb, "press")) {
                presses.push_back({arg, now, true});
                presses.push_back({arg, now + u64(ms) * 1000000ULL, false});
                std::stable_sort(presses.begin(), presses.end(), [](const Press& a, const Press& b) { return a.at < b.at; });
            } else if (!strcmp(verb, "shot")) {
                shot_file = g_display_ctl + L"\\" + widen(arg) + L".bmp";
            }
        }
    }
    struct Press { std::string action; u64 at; bool down; };
    std::vector<Press> presses;  // --shot-press, in time order: each press, then its release 150 ms later

    void plan_presses(u64 t0) {
        size_t i = 0;
        while (i < g_display_press.size()) {
            size_t j = g_display_press.find(',', i);
            if (j == std::string::npos) j = g_display_press.size();
            const std::string item = g_display_press.substr(i, j - i);
            i = j + 1;
            const size_t at = item.find('@');
            if (at == std::string::npos) continue;
            const u64 t = t0 + u64(atof(item.c_str() + at + 1) * 1e9);
            presses.push_back({item.substr(0, at), t, true});
            presses.push_back({item.substr(0, at), t + 150000000ULL, false});
        }
        std::stable_sort(presses.begin(), presses.end(), [](const Press& a, const Press& b) { return a.at < b.at; });
    }
    void run_presses() {
        if (presses.empty() || mono_ns() < presses.front().at) return;
        const Press p = presses.front();
        presses.erase(presses.begin());
        const unsigned vk = input_vk(p.action.c_str());  // the keyboard is set up after the screen
        if (!vk) {
            if (p.down) logf("[display] --shot-press %s: no such key on this title\n", p.action.c_str());
            return;
        }
        input_key(vk, p.down);
        if (p.down) logf("[display] --shot-press %s\n", p.action.c_str());
    }
    std::vector<u8> rgba_tmp;
    Hud hud;
    Guide guide;
    Splash splash;
    u64 splash_hold_until = 0;  // opaque until this time
    u64 splash_until = 0;       // fully gone after this; 0 = inactive

    Renderer(int w, int h) : fb_w(w), fb_h(h) {
        memset(uni_loc, -1, sizeof uni_loc);
        memset(attr_loc, -1, sizeof attr_loc);
    }

    int attr_resolve(u32 tok) const {
        if (tok < ATTR_TOKEN_BASE) return int(tok);
        tok -= ATTR_TOKEN_BASE;
        const u32 g = tok / ATTR_PER_PROG, slot = tok % ATTR_PER_PROG;
        return g < MAXPROG ? attr_loc[g][slot] : -1;
    }
    // A mipmapped MIN_FILTER on a texture that only has level 0 makes it
    // incomplete, and GL ES samples an incomplete texture as opaque black;
    // the machine's Vivante driver shows level 0 instead. So does this.
    void fix_min_filter() {
        if (cur_tex >= MAXNAME) return;
        const u16 mf = min_filter[cur_tex];
        if (tex_mips[cur_tex]) {  // real mip levels: the game's own filter
            if (mf) gl.TexParameteri(0x0DE1, 0x2801, mf);
            return;
        }
        if (!mf) { default_filters(); return; }
        if (mf >= 0x2700 && mf <= 0x2703) {  // *_MIPMAP_*: NEAREST for 0x2700/0x2702, LINEAR for 0x2701/0x2703
            gl.TexParameteri(0x0DE1, 0x2801, (mf & 1) ? 0x2601 : 0x2600);
            static int said;
            if (said < 5) {
                said++;
                logf("[display] texture %u: mipmap filter 0x%x without mip levels, level 0 shown\n", cur_tex, mf);
            }
        }
    }
    void default_filters() {  // a level-0-only texture is incomplete under the default MIN_FILTER
        gl.TexParameteri(0x0DE1, 0x2801, 0x2601);
        gl.TexParameteri(0x0DE1, 0x2800, 0x2601);
        gl.TexParameteri(0x0DE1, 0x2802, 0x812F);
        gl.TexParameteri(0x0DE1, 0x2803, 0x812F);
    }
    unsigned make_target(unsigned& tex) {
        unsigned fbo;
        gl.GenTextures(1, &tex);
        gl.BindTexture(0x0DE1, tex);
        gl.TexImage2D(0x0DE1, 0, 0x1908, fb_w, fb_h, 0, 0x1908, 0x1401, nullptr);
        default_filters();
        gl.GenFramebuffers(1, &fbo);
        gl.BindFramebuffer(0x8D40, fbo);
        gl.FramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, tex, 0);
        gl.BindTexture(0x0DE1, 0);
        return fbo;
    }

    bool splash_active() const { return splash_until != 0 && mono_ns() < splash_until; }

    // 1 = opaque splash, 0 = gone; smoothstep during the fade
    float splash_alpha() const {
        if (splash_until == 0) return 0.f;
        const u64 now = mono_ns();
        if (now < splash_hold_until) return 1.f;
        if (now >= splash_until) return 0.f;
        float t = float(now - splash_hold_until) / float(SPLASH_FADE_NS);
        t = t * t * (3.f - 2.f * t);
        return 1.f - t;
    }

    void show_splash(float alpha) {
        splash.draw(wnd, dpy, surf, alpha, fbo_screen, fb_w, fb_h);
        gl.BindFramebuffer(0x8D40, map_fbo[cur_guest_fbo < MAXFBO ? cur_guest_fbo : 0]);
    }

    // --shot: the game's frame at its own size with the stats panel in its
    // top-left corner, as the window shows them, written as a 32-bit BMP
    // (bottom-up, like GL's rows). Called inside present(), which restores state.
    void take_shot(const std::wstring& file) {
        unsigned tex = 0, fbo = 0;
        int bound = 0, active = 0, pack_buf = 0, pack_align = 0;
        gl.GetIntegerv(0x84E0, &active);
        gl.ActiveTexture(0x84C0);
        gl.GetIntegerv(0x8069, &bound);
        gl.GenTextures(1, &tex);
        gl.BindTexture(0x0DE1, tex);
        gl.TexImage2D(0x0DE1, 0, 0x1908, fb_w, fb_h, 0, 0x1908, 0x1401, nullptr);
        gl.BindTexture(0x0DE1, unsigned(bound));
        gl.ActiveTexture(unsigned(active));
        gl.GenFramebuffers(1, &fbo);
        gl.BindFramebuffer(0x8CA9, fbo);  // DRAW
        gl.FramebufferTexture2D(0x8CA9, 0x8CE0, 0x0DE1, tex, 0);
        gl.BindFramebuffer(0x8CA8, fbo_screen);
        gl.BlitFramebuffer(0, 0, fb_w, fb_h, 0, 0, fb_w, fb_h, 0x4000, 0x2600);
        gl.BindFramebuffer(0x8CA8, hud.fbo);
        gl.BlitFramebuffer(0, 0, Hud::W, Hud::H, 8, fb_h - 8, 8 + Hud::W, fb_h - 8 - Hud::H, 0x4000, 0x2600);
        gl.BindFramebuffer(0x8CA8, fbo);
        gl.GetIntegerv(0x88ED, &pack_buf);    // PIXEL_PACK_BUFFER_BINDING
        gl.GetIntegerv(0x0D05, &pack_align);  // PACK_ALIGNMENT
        if (pack_buf) gl.BindBuffer(0x88EB, 0);
        gl.PixelStorei(0x0D05, 4);
        std::vector<u32> px(size_t(fb_w) * fb_h);
        gl.ReadPixels(0, 0, fb_w, fb_h, 0x1908, 0x1401, px.data());
        gl.PixelStorei(0x0D05, pack_align);
        if (pack_buf) gl.BindBuffer(0x88EB, unsigned(pack_buf));
        gl.BindFramebuffer(0x8D40, 0);
        gl.DeleteFramebuffers(1, &fbo);
        gl.DeleteTextures(1, &tex);
        for (u32& p : px) p = (p & 0xff00ff00u) | ((p & 0xff) << 16) | ((p >> 16) & 0xff) | 0xff000000u;  // RGBA -> BGRA
        BITMAPFILEHEADER fh{};
        BITMAPINFOHEADER ih{};
        ih.biSize = sizeof ih;
        ih.biWidth = fb_w;
        ih.biHeight = fb_h;  // bottom-up
        ih.biPlanes = 1;
        ih.biBitCount = 32;
        const DWORD bytes = DWORD(px.size() * 4);
        fh.bfType = 0x4D42;
        fh.bfOffBits = sizeof fh + sizeof ih;
        fh.bfSize = fh.bfOffBits + bytes;
        const std::wstring tmp = file + L".tmp";  // whole or not at all: a tool polls for the file
        HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        DWORD n = 0;
        const bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, &fh, sizeof fh, &n, nullptr) &&
                        WriteFile(f, &ih, sizeof ih, &n, nullptr) && WriteFile(f, px.data(), bytes, &n, nullptr);
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        if (ok) MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
        logf("[display] screenshot %s (%dx%d, frame %llu)\n", ok ? "written" : "NOT written", fb_w, fb_h, frames);
    }

    // guest FBO 0 is an offscreen texture of the game's size; the window gets
    // it scaled to fit, letterboxed, at every swap
    void present() {
        frames++;
        if (const float a = splash_alpha(); a > 0.f) {
            show_splash(a);
            return;
        }
        splash_until = 0;
        splash_hold_until = 0;
        RECT rc;
        GetClientRect(wnd, &rc);
        const int ww = rc.right, wh = rc.bottom;
        if (ww <= 0 || wh <= 0) return;
        int dw = ww, dh = int(s64(ww) * fb_h / fb_w);
        if (dh > wh) { dh = wh; dw = int(s64(wh) * fb_w / fb_h); }
        const int dx = (ww - dw) / 2, dy = (wh - dh) / 2;
        float cc[4];
        unsigned char cm[4];
        gl.GetFloatv(0x0C22, cc);    // COLOR_CLEAR_VALUE
        gl.GetBooleanv(0x0C23, cm);  // COLOR_WRITEMASK
        const bool scis = gl.IsEnabled(0x0C11);
        if (scis) gl.Disable(0x0C11);
        gl.ColorMask(1, 1, 1, 1);
        gl.BindFramebuffer(0x8D40, 0);
        gl.ClearColor(0, 0, 0, 1);
        gl.Clear(0x4000);
        gl.BindFramebuffer(0x8CA8, fbo_screen);  // READ
        gl.BlitFramebuffer(0, 0, fb_w, fb_h, dx, dy, dx + dw, dy + dh, 0x4000, 0x2601);
        if (g_guide_on) {
            if (guide.for_w != ww || guide.for_h != wh) guide.ok = guide.render(ww, wh);
            if (guide.ok) {
                gl.BindFramebuffer(0x8D40, 0);
                gl.BindFramebuffer(0x8CA8, guide.fbo);
                // centered; the bitmap is top-down, GL bottom-up: flipped
                const int x0 = (ww - guide.w) / 2, y0 = (wh + guide.h) / 2;
                gl.BlitFramebuffer(0, 0, guide.w, guide.h, x0, y0, x0 + guide.w, y0 - guide.h, 0x4000, 0x2600);
            }
        }
        if (g_hud_on) {
            if (!hud.ready && !hud.dc) hud.init();
            if (hud.ready) {
                hud.update(mono_ns(), frames, waited_ns);
                gl.BindFramebuffer(0x8D40, 0);
                gl.BindFramebuffer(0x8CA8, hud.fbo);
                // the bitmap is top-down, GL is bottom-up: flip, top-left corner of the window
                const int x0 = 8, y0 = wh - 8;
                gl.BlitFramebuffer(0, 0, Hud::W, Hud::H, x0, y0, x0 + Hud::W, y0 - Hud::H, 0x4000, 0x2600);
            }
        }
        if (shot_at && mono_ns() >= shot_at) {
            shot_at = 0;
            shot_file = g_display_shot;
        }
        if (!shot_file.empty() && hud.ready) {
            take_shot(shot_file);
            shot_file.clear();
        }
        egl.SwapBuffers(dpy, surf);
        gl.BindFramebuffer(0x8D40, map_fbo[cur_guest_fbo < MAXFBO ? cur_guest_fbo : 0]);
        gl.ClearColor(cc[0], cc[1], cc[2], cc[3]);
        gl.ColorMask(cm[0], cm[1], cm[2], cm[3]);
        if (scis) gl.Enable(0x0C11);
    }

    // SPIKE display 2 (Star Wars' playfield LCD, Stranger Things' projector).
    // The game already draws it into fbo_screen2. Visual Pinball copies a window
    // onto the playfield flasher, and it only reads a window the compositor is
    // still painting: a hidden window and one parked off the desktop both come
    // back black. This one stays on the monitor, covered by the backbox window
    // (that one is topmost and larger), with no taskbar button. One context, a
    // second surface.
    static constexpr int kPlayW = 640, kPlayH = 360;

    void keep_under_backbox() {
        RECT mr{}, pr{};
        GetWindowRect(wnd, &mr);
        GetWindowRect(wnd2, &pr);
        if (pr.left == mr.left && pr.top == mr.top && pr.right - pr.left == kPlayW && pr.bottom - pr.top == kPlayH)
            return;
        // not topmost: the backbox window, which is, hides it completely
        SetWindowPos(wnd2, HWND_NOTOPMOST, mr.left, mr.top, kPlayW, kPlayH, SWP_NOACTIVATE);
    }

    bool open_playfield() {
        if (wnd2) return surf2 != nullptr;
        RECT mr{};
        GetWindowRect(wnd, &mr);
        wnd2 = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"unspike-display", UNSPIKE_PLAYFIELD_WTITLE,
                               kWndStyle, mr.left, mr.top, kPlayW, kPlayH, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!wnd2) {
            logf("[display] playfield window: CreateWindow failed\n");
            return false;
        }
        surf2 = egl.CreateWindowSurface(dpy, cfg, wnd2, nullptr);
        if (!surf2) {
            logf("[display] playfield window: EGL surface failed (0x%x)\n", egl.GetError());
            DestroyWindow(wnd2);
            wnd2 = nullptr;
            return false;
        }
        // twice, as the main window: a process the launcher started comes up hidden.
        // behind the backbox window, so this one frame is not what the player sees
        ShowWindow(wnd2, SW_SHOWNOACTIVATE);
        ShowWindow(wnd2, SW_SHOWNOACTIVATE);
        keep_under_backbox();
        logf("[display] playfield window %dx%d (%s), covered by the backbox window\n", kPlayW, kPlayH,
             UNSPIKE_PLAYFIELD_TITLE);
        return true;
    }

    void present_playfield() {
        if (!open_playfield()) return;
        RECT rc;
        GetClientRect(wnd2, &rc);
        const int ww = rc.right, wh = rc.bottom;
        if (ww <= 0 || wh <= 0) return;
        int dw = ww, dh = int(s64(ww) * fb_h / fb_w);
        if (dh > wh) { dh = wh; dw = int(s64(wh) * fb_w / fb_h); }
        const int dx = (ww - dw) / 2, dy = (wh - dh) / 2;
        float cc[4];
        unsigned char cm[4];
        gl.GetFloatv(0x0C22, cc);
        gl.GetBooleanv(0x0C23, cm);
        const bool scis = gl.IsEnabled(0x0C11);
        if (scis) gl.Disable(0x0C11);
        gl.ColorMask(1, 1, 1, 1);
        if (!egl.MakeCurrent(dpy, surf2, surf2, ctx)) return;
        gl.BindFramebuffer(0x8D40, 0);
        gl.ClearColor(0, 0, 0, 1);
        gl.Clear(0x4000);
        gl.BindFramebuffer(0x8CA8, fbo_screen2);
        gl.BlitFramebuffer(0, 0, fb_w, fb_h, dx, dy, dx + dw, dy + dh, 0x4000, 0x2601);
        egl.SwapBuffers(dpy, surf2);
        keep_under_backbox();
        egl.MakeCurrent(dpy, surf, surf, ctx);
        gl.BindFramebuffer(0x8D40, map_fbo[cur_guest_fbo < MAXFBO ? cur_guest_fbo : 0]);
        gl.ClearColor(cc[0], cc[1], cc[2], cc[3]);
        gl.ColorMask(cm[0], cm[1], cm[2], cm[3]);
        if (scis) gl.Enable(0x0C11);
    }

    void dispatch(u32 op, const u8* pl, u32 len) {
        const u32* u = reinterpret_cast<const u32*>(pl);
        const float* fv = reinterpret_cast<const float*>(pl);
        if (trace_left) {  // UNSPIKE_GL_TRACE_AT=<frame>: every op of that frame, in the log
            char t[200];
            int n = snprintf(t, sizeof t, "[gltrace] op %u len %u fbo %u tex %u (st %u mf %x):", op, len, cur_guest_fbo,
                             cur_tex, cur_tex < MAXNAME ? tex_stored[cur_tex] : 9, cur_tex < MAXNAME ? min_filter[cur_tex] : 0);
            for (u32 i = 0; i < std::min<u32>(len / 4, 8) && n < 180; i++) n += snprintf(t + n, sizeof t - n, " %x", u[i]);
            logf("%s\n", t);
            if (op == OP_SWAP) trace_left--;
        }
        switch (op) {
        case OP_SWAP:
            if (++swaps == trace_at) trace_left = 1;
            if (cur_tgt == 0) present();
            else present_playfield();
            hdr->frame_ack++;
            break;
        case OP_TARGET:  // display 0 is the backbox; star_wars uses 2 for the playfield LCD
            cur_tgt = int(u[0]);
            if (cur_tgt && !fbo_screen2) {
                fbo_screen2 = make_target(tex_screen2);
                logf("[display] the game also draws to display %d (the playfield window)\n", cur_tgt);
            }
            map_fbo[0] = cur_tgt ? fbo_screen2 : fbo_screen;
            if (cur_guest_fbo == 0) gl.BindFramebuffer(0x8D40, map_fbo[0]);
            break;
        case OP_VIEWPORT: gl.Viewport(int(u[0]), int(u[1]), int(u[2]), int(u[3])); break;
        case OP_SCISSOR: gl.Scissor(int(u[0]), int(u[1]), int(u[2]), int(u[3])); break;
        case OP_CLEARCOLOR: gl.ClearColor(fv[0], fv[1], fv[2], fv[3]); break;
        case OP_CLEAR: gl.Clear(u[0]); break;
        case OP_ENABLE: gl.Enable(u[0]); break;
        case OP_DISABLE: gl.Disable(u[0]); break;
        case OP_BLENDFUNC: gl.BlendFunc(u[0], u[1]); break;
        case OP_BLENDFUNCSEP: gl.BlendFuncSeparate(u[0], u[1], u[2], u[3]); break;
        case OP_BLENDEQ: gl.BlendEquation(u[0]); break;
        case OP_BLENDEQSEP: gl.BlendEquationSeparate(u[0], u[1]); break;

        case OP_GENTEX:
            if (u[0] < MAXNAME) {
                gl.GenTextures(1, &map_tex[u[0]]);
                tex_stored[u[0]] = 0;
                tex_mips[u[0]] = 0;
                min_filter[u[0]] = 0;
            }
            break;
        case OP_DELTEX:
            if (u[0] < MAXNAME && map_tex[u[0]]) {
                gl.DeleteTextures(1, &map_tex[u[0]]);
                map_tex[u[0]] = 0;
            }
            break;
        case OP_BINDTEX:
            cur_tex = u[1];
            gl.BindTexture(u[0], u[1] < MAXNAME ? map_tex[u[1]] : 0);
            break;
        case OP_ACTIVETEX: gl.ActiveTexture(u[0]); break;
        case OP_TEXPARAM:
            if (u[1] == 0x2801 && cur_tex < MAXNAME) min_filter[cur_tex] = u16(u[2]);
            gl.TexParameteri(u[0], u[1], int(u[2]));
            if (u[0] == 0x0DE1 && u[1] == 0x2801 && cur_tex < MAXNAME && tex_stored[cur_tex]) fix_min_filter();
            break;
        case OP_TEXIMAGE:
            gl.TexImage2D(0x0DE1, int(u[0]), int(u[1]), int(u[2]), int(u[3]), 0, u[4], u[5], u[6] ? pl + 28 : nullptr);
            if (cur_tex < MAXNAME) {
                if (u[0]) tex_mips[cur_tex] = 1;
                else tex_stored[cur_tex] = 1;
                fix_min_filter();
            }
            break;
        case OP_TEXDIRECT: {  // Vivante direct texture: video (I420) or plain RGBA
            const u32 w = u[0], h = u[1], fmt = u[2], src = u[3];
            if (len < 24 || !w || !h) break;
            const u8* px = nullptr;
            if (src == SRC_INLINE && len >= 24 + u[5]) px = pl + 24;
            if (src == SRC_VIDSHM && video_ring() && u64(u[4]) + u[5] <= video_ring_bytes())
                px = video_ring() + u[4];  // a frame the video decoder put in the padvid ring
            if (getenv("UNSPIKE_VIDEO_LOG") && cur_tex < MAXNAME && !tex_said[cur_tex]) {
                tex_said[cur_tex] = 1;
                logf("[display] direct texture %u: %ux%u fmt 0x%x src %u off %u bytes %u%s\n", cur_tex, w, h, fmt, src,
                     u[4], u[5], px ? "" : " (no pixels)");
            }
            if (!px) {
                static bool said;
                if (!said) { said = true; logf("[display] a video frame outside any ring: skipped\n"); }
                break;
            }
            if (fmt == VIV_I420) {
                i420_to_rgba(px, w, h, rgba_tmp);
                px = rgba_tmp.data();
            } else if (fmt != 0x1908) {
                static bool said;
                if (!said) { said = true; logf("[display] direct texture format 0x%x not supported\n", fmt); }
                break;
            }
            gl.TexImage2D(0x0DE1, 0, 0x1908, int(w), int(h), 0, 0x1908, 0x1401, px);
            if (cur_tex < MAXNAME) {
                tex_stored[cur_tex] = 3;  // (1 image, 2 compressed, 3 direct, 4 FBO default: for the trace)
                const u16 mf = min_filter[cur_tex];
                if (!mf) default_filters();
                else if (mf >= 0x2700 && mf <= 0x2703) gl.TexParameteri(0x0DE1, 0x2801, 0x2601);  // no mip chain
            }
            break;
        }
        case OP_TEXSUBIMAGE:
            gl.TexSubImage2D(0x0DE1, int(u[0]), int(u[1]), int(u[2]), int(u[3]), int(u[4]), u[5], u[6],
                             u[7] ? pl + 32 : nullptr);
            break;
        case OP_TEXCOMPRESSED: {
            const u32 lvl = u[0], fmt = u[1], w = u[2], h = u[3], n = u[4];
            const bool ours = cur_tex < MAXNAME;
            if (ours && lvl == 0) tex_rgba[cur_tex] = is_dxt(fmt) && ((w | h) & 3);  // ANGLE would refuse it
            if (ours && tex_rgba[cur_tex] && n && dxt_decode(fmt, pl + 20, std::min(n, len - 20), w, h, rgba_tmp)) {
                gl.TexImage2D(0x0DE1, int(lvl), 0x1908, int(w), int(h), 0, 0x1908, 0x1401, rgba_tmp.data());
                if (lvl == 0 && rgba_said < 3) {
                    rgba_said++;
                    logf("[display] DXT texture %ux%u (not a multiple of 4) decoded to RGBA\n", w, h);
                }
            } else {
                gl.CompressedTexImage2D(0x0DE1, int(lvl), fmt, int(w), int(h), 0, int(n), n ? pl + 20 : nullptr);
            }
            if (cur_tex < MAXNAME) {
                if (u[0]) tex_mips[cur_tex] = 1;
                else tex_stored[cur_tex] = 2;
                fix_min_filter();
            }
            {  // anything ANGLE still refuses leaves the texture black: say so
                static int refused;
                const unsigned err = gl.GetError();
                if (err && refused < 10) {
                    refused++;
                    logf("[display] compressed texture %ux%u format 0x%x refused (GL error 0x%x): it will be black\n",
                         w, h, fmt, err);
                }
            }
            break;
        }
        case OP_TEXCOMPRESSEDSUB: {
            const u32 lvl = u[0], x = u[1], y = u[2], w = u[3], h = u[4], fmt = u[5], n = u[6];
            if (!n) break;
            if (cur_tex < MAXNAME && tex_rgba[cur_tex]) {  // a texture decoded to RGBA takes RGBA updates
                if (dxt_decode(fmt, pl + 28, std::min(n, len - 28), w, h, rgba_tmp))
                    gl.TexSubImage2D(0x0DE1, int(lvl), int(x), int(y), int(w), int(h), 0x1908, 0x1401, rgba_tmp.data());
            } else {
                gl.CompressedTexSubImage2D(0x0DE1, int(lvl), int(x), int(y), int(w), int(h), fmt, int(n), pl + 28);
            }
            break;
        }

        case OP_GENBUF: if (u[0] < MAXNAME) gl.GenBuffers(1, &map_buf[u[0]]); break;
        case OP_DELBUF:
            if (u[0] < MAXNAME && map_buf[u[0]]) {
                gl.DeleteBuffers(1, &map_buf[u[0]]);
                map_buf[u[0]] = 0;
            }
            break;
        case OP_BINDBUF: {
            const unsigned host = u[1] < MAXNAME ? map_buf[u[1]] : 0;
            if (u[0] == 0x8892) cur_array_buf = host;
            else if (u[0] == 0x8893) vao_elem[cur_vao] = host ? 1 : 0;
            gl.BindBuffer(u[0], host);
            break;
        }
        case OP_BUFDATA: gl.BufferData(u[0], intptr_t(u[2]), len > 12 ? pl + 12 : nullptr, u[1]); break;
        case OP_BUFSUBDATA: gl.BufferSubData(u[0], intptr_t(u[1]), intptr_t(u[2]), len > 12 ? pl + 12 : nullptr); break;

        case OP_GENVAO:
            if (u[0] < MAXVAO) {
                gl.GenVertexArrays(1, &map_vao[u[0]]);
                vao_on[u[0]] = vao_backed[u[0]] = 0;
                vao_elem[u[0]] = 0;
            }
            break;
        case OP_BINDVAO:
            cur_vao = u[0] < MAXVAO ? u[0] : 0;
            gl.BindVertexArray(map_vao[cur_vao]);
            break;
        case OP_VERTEXATTRIB: {
            const int idx = attr_resolve(u[0]);
            if (idx < 0) break;
            if (idx < 16) {
                if (cur_array_buf) vao_backed[cur_vao] |= u16(1u << idx);
                else vao_backed[cur_vao] &= u16(~(1u << idx));
            }
            gl.VertexAttribPointer(unsigned(idx), int(u[1]), u[2], u8(u[3]), int(u[4]),
                                   reinterpret_cast<const void*>(uintptr_t(u[5])));
            break;
        }
        case OP_ENABLEATTRIB: {
            const int idx = attr_resolve(u[0]);
            if (idx < 0) break;
            if (idx < 16) vao_on[cur_vao] |= u16(1u << idx);
            gl.EnableVertexAttribArray(unsigned(idx));
            break;
        }
        case OP_DISABLEATTRIB: {
            const int idx = attr_resolve(u[0]);
            if (idx < 0) break;
            if (idx < 16) vao_on[cur_vao] &= u16(~(1u << idx));
            gl.DisableVertexAttribArray(unsigned(idx));
            break;
        }
        case OP_REGATTRIB: {
            const u32 g = u[0], slot = u[1];
            if (g >= MAXPROG || slot >= ATTR_PER_PROG) break;
            const std::string name(reinterpret_cast<const char*>(pl + 8), len > 8 ? std::min<u32>(len - 8, 39) : 0);
            attr_loc[g][slot] = gl.GetAttribLocation(map_obj[g], name.c_str());
            break;
        }

        case OP_CREATESHADER:
            if (u[0] < MAXNAME) {
                map_obj[u[0]] = gl.CreateShader(u[1]);
                shader_src[u[0]].clear();
            }
            break;
        case OP_CREATEPROGRAM: if (u[0] < MAXNAME) map_obj[u[0]] = gl.CreateProgram(); break;
        case OP_SHADERSOURCE:
            if (u[0] < MAXNAME && len >= 8 + u[1]) shader_src[u[0]].append(reinterpret_cast<const char*>(pl + 8), u[1]);
            break;
        case OP_COMPILESHADER:
            if (u[0] < MAXNAME) {
                const char* s = shader_src[u[0]].c_str();
                gl.ShaderSource(map_obj[u[0]], 1, &s, nullptr);
                gl.CompileShader(map_obj[u[0]]);
                int ok = 0;
                gl.GetShaderiv(map_obj[u[0]], 0x8B81, &ok);
                if (!ok) {
                    char log[2048] = {};
                    gl.GetShaderInfoLog(map_obj[u[0]], sizeof log, nullptr, log);
                    logf("[display] shader %u failed to compile:\n%s\n", u[0], log);
                }
            }
            break;
        case OP_ATTACHSHADER:
            if (u[0] < MAXNAME && u[1] < MAXNAME) gl.AttachShader(map_obj[u[0]], map_obj[u[1]]);
            break;
        case OP_BINDATTRIBLOC: {
            const std::string name(reinterpret_cast<const char*>(pl + 8), len > 8 ? std::min<u32>(len - 8, 63) : 0);
            if (u[0] < MAXNAME) gl.BindAttribLocation(map_obj[u[0]], u[1], name.c_str());
            break;
        }
        case OP_LINKPROGRAM: {
            const u32 g = u[0];
            if (g >= MAXNAME) break;
            gl.LinkProgram(map_obj[g]);
            int ok = 0;
            gl.GetProgramiv(map_obj[g], 0x8B82, &ok);
            if (!ok) {
                char log[2048] = {};
                gl.GetProgramInfoLog(map_obj[g], sizeof log, nullptr, log);
                logf("[display] program %u failed to link:\n%s\n", g, log);
            }
            if (g < MAXPROG)  // uniform names registered before the link resolve only now
                for (u32 k = 0; k < MAXUNI; k++)
                    if (uni_name[g][k][0]) uni_loc[g][k] = gl.GetUniformLocation(map_obj[g], uni_name[g][k]);
            break;
        }
        case OP_USEPROGRAM: if (u[0] < MAXNAME) gl.UseProgram(map_obj[u[0]]); break;
        case OP_REGUNIFORM: {
            const u32 g = u[0], slot = u[1], n = len > 8 ? std::min<u32>(len - 8, 39) : 0;
            if (g >= MAXPROG || slot >= MAXUNI) break;
            memcpy(uni_name[g][slot], pl + 8, n);
            uni_name[g][slot][n] = 0;
            uni_loc[g][slot] = gl.GetUniformLocation(map_obj[g], uni_name[g][slot]);
            break;
        }
        case OP_UNIFORM: {
            const u32 g = u[0], slot = u[1], kind = u[2];
            if (g >= MAXPROG || slot >= MAXUNI) break;
            const int loc = uni_loc[g][slot];
            const float* f = reinterpret_cast<const float*>(pl + 12);
            if (loc < 0) break;
            switch (kind) {
            case U1F: gl.Uniform1f(loc, f[0]); break;
            case U2F: gl.Uniform2f(loc, f[0], f[1]); break;
            case U3F: gl.Uniform3f(loc, f[0], f[1], f[2]); break;
            case U4F: gl.Uniform4f(loc, f[0], f[1], f[2], f[3]); break;
            case U4FV: gl.Uniform4fv(loc, 1, f); break;
            case UM4FV: gl.UniformMatrix4fv(loc, 1, 0, f); break;
            case U1I: gl.Uniform1i(loc, *reinterpret_cast<const int*>(f)); break;
            }
            break;
        }

        case OP_GENFBO: if (u[0] && u[0] < MAXFBO) gl.GenFramebuffers(1, &map_fbo[u[0]]); break;
        case OP_BINDFBO:
            if (u[0] == 0x8D40 || u[0] == 0x8CA9) cur_guest_fbo = u[1];
            gl.BindFramebuffer(u[0], u[1] < MAXFBO ? map_fbo[u[1]] : 0);
            break;
        case OP_FBOTEX: {
            const u32 g = u[3];
            if (g < MAXNAME && !map_tex[g]) gl.GenTextures(1, &map_tex[g]);
            if (g < MAXNAME && !tex_stored[g]) {  // an attachment with no storage: give it fb-sized RGBA
                int prev = 0;
                gl.GetIntegerv(0x8069, &prev);
                gl.BindTexture(0x0DE1, map_tex[g]);
                gl.TexImage2D(0x0DE1, 0, 0x1908, fb_w, fb_h, 0, 0x1908, 0x1401, nullptr);
                gl.TexParameteri(0x0DE1, 0x2801, 0x2601);
                gl.TexParameteri(0x0DE1, 0x2800, 0x2601);
                gl.BindTexture(0x0DE1, unsigned(prev));
                tex_stored[g] = 4;
            }
            gl.FramebufferTexture2D(u[0], u[1], u[2], g < MAXNAME ? map_tex[g] : 0, int(u[4]));
            break;
        }

        // the draw guard: an enabled attribute with no buffer would make GL read client memory
        case OP_DRAWARRAYS:
            if (vao_on[cur_vao] & u16(~vao_backed[cur_vao])) { skipped_draws++; break; }
            gl.DrawArrays(u[0], int(u[1]), int(u[2]));
            break;
        case OP_DRAWELEMENTS:
            if ((vao_on[cur_vao] & u16(~vao_backed[cur_vao])) || !vao_elem[cur_vao]) { skipped_draws++; break; }
            gl.DrawElements(u[0], int(u[1]), u[2], reinterpret_cast<const void*>(uintptr_t(u[3])));
            break;
        case OP_NOP: break;
        default:
            if (++unknown_ops < 8) logf("[display] unknown GL op %u (len %u) - the picture will be wrong\n", op, len);
        }
    }

    void ring_get(u64 at, void* dst, u32 n) const {
        const u32 off = u32(at % ring_bytes), first = ring_bytes - off;
        if (n <= first) memcpy(dst, ring + off, n);
        else {
            memcpy(dst, ring + off, first);
            memcpy(static_cast<u8*>(dst) + first, ring, n - first);
        }
    }

    bool pump() {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) return false;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        return !closing;
    }

    // borderless chrome: WS_THICKFRAME keeps system resize, WM_NCCALCSIZE eats the
    // frame visually, WM_NCHITTEST makes the whole surface draggable and the edges
    // still resize (also when there is no visible border).
    static constexpr int kResizeBorder = 8;
    static constexpr DWORD kWndStyle = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_SYSMENU;
    static constexpr DWORD kWndExStyle = WS_EX_TOPMOST | WS_EX_APPWINDOW;

    static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
        const bool primary = !g_primary_wnd || h == g_primary_wnd;
        if (m == WM_CLOSE) {
            if (!primary) return 0;  // the playfield window stays: the table copies it
            // closing the screen stops the emulator, as closing the cabinet would
            logf("[display] window closed - stopping\n");
            ExitProcess(0);
        }
        if (m == WM_NCCALCSIZE && w) return 0;  // client area = whole window (no caption/frame)
        if (m == WM_NCHITTEST) {
            if (IsZoomed(h)) return HTCAPTION;  // maximized: drag/double-click to restore, no edge resize
            POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            RECT wr;
            GetWindowRect(h, &wr);
            const int x = pt.x - wr.left, y = pt.y - wr.top;
            const int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
            const int b = kResizeBorder;
            const bool left = x < b, right = x >= ww - b, top = y < b, bottom = y >= wh - b;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
            return HTCAPTION;  // drag from anywhere in the content
        }
        if (primary && m == WM_KEYDOWN && w == VK_F1 && !(l & (1 << 30))) {  // F1: stats panel on/off
            g_hud_on = !g_hud_on;
            return 0;
        }
        if (primary && m == WM_KEYDOWN && w == VK_F2 && !(l & (1 << 30))) {  // F2: the guide on/off, remembered
            g_guide_on = !g_guide_on;
            state_set(L"guide", g_guide_on ? 1 : 0);
            return 0;
        }
        // the window's place, saved when a move or a resize ends, and on maximize / restore
        if (primary && m == WM_ENTERSIZEMOVE) g_sizing = true;
        if (primary && m == WM_EXITSIZEMOVE) {
            g_sizing = false;
            save_placement(h);
        }
        if (primary && m == WM_SIZE && (w == SIZE_MAXIMIZED || w == SIZE_RESTORED) && (w == SIZE_MAXIMIZED) != g_zoomed) {
            g_zoomed = w == SIZE_MAXIMIZED;
            save_placement(h);
        }
        // Test mode (not --no-activate / VPX): Escape closes the screen and stops the run
        if (primary && m == WM_KEYDOWN && w == VK_ESCAPE && !(l & (1 << 30)) && !g_display_noactivate) {
            PostMessageW(h, WM_CLOSE, 0, 0);
            return 0;
        }
        // the cabinet's buttons (input.cpp); auto-repeat is not a new press
        if (m == WM_KEYDOWN || m == WM_SYSKEYDOWN || m == WM_KEYUP || m == WM_SYSKEYUP) {
            const bool down = m == WM_KEYDOWN || m == WM_SYSKEYDOWN;
            if (down && (l & (1 << 30))) return 0;
            if (input_key(key_from_msg(w, l), down)) return 0;
        }
        if (m == WM_KILLFOCUS) input_release_all();
        return DefWindowProcW(h, m, w, l);
    }

    bool open_window(std::string& why) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = wndproc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
        wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        wc.lpszClassName = L"unspike-display";
        RegisterClassW(&wc);
        // the game's size, shrunk to fit the work area (borderless: size = client size)
        RECT wa;
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        int cw = fb_w, ch = fb_h;
        const int maxw = (wa.right - wa.left) * 9 / 10, maxh = (wa.bottom - wa.top) * 9 / 10;
        if (cw > maxw) { ch = ch * maxw / cw; cw = maxw; }
        if (ch > maxh) { cw = cw * maxh / ch; ch = maxh; }
        // always on top: the game's screen stays over the Visual Pinball table (or any other window)
        wnd = CreateWindowExW(kWndExStyle, wc.lpszClassName, UNSPIKE_SCREEN_WTITLE,
                              kWndStyle, CW_USEDEFAULT, CW_USEDEFAULT, cw, ch, nullptr, nullptr, wc.hInstance, nullptr);
        if (!wnd) { why = "CreateWindow failed"; return false; }
        g_primary_wnd = wnd;
        // where it was last time, for this machine (screen.ini)
        g_guide_on = state_get(L"guide", 1) != 0;
        if (!g_display_shot.empty() || !g_display_ctl.empty()) {  // screenshots: stats panel on from the start, so its numbers are settled
            g_guide_on = false;
            g_hud_on = true;
            if (!g_display_shot.empty()) shot_at = mono_ns() + u64(g_display_shot_at * 1e9);
        }
        const bool maximized = restore_placement(wnd);
        // twice: the first ShowWindow of a process follows its STARTUPINFO, and
        // the launcher starts unspike hidden (it has no console to show).
        // --no-activate (a run Visual Pinball started): shown without taking the
        // keyboard from the table
        const int how = g_display_noactivate ? SW_SHOWNOACTIVATE : maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
        ShowWindow(wnd, how);
        ShowWindow(wnd, how);
        if (maximized && g_display_noactivate) {
            // no way to show a window maximized without activating it: mark it
            // maximized and give it its monitor's work area, without activation
            // (a double-click restores it to its saved rectangle as usual)
            MONITORINFO mi{};
            mi.cbSize = sizeof mi;
            GetMonitorInfoW(MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST), &mi);
            SetWindowLongW(wnd, GWL_STYLE, GetWindowLongW(wnd, GWL_STYLE) | WS_MAXIMIZE);
            const RECT& r = mi.rcWork;
            SetWindowPos(wnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOACTIVATE | SWP_NOZORDER | SWP_FRAMECHANGED);
        }
        g_zoomed = IsZoomed(wnd) != FALSE;
        g_placed = true;

        dpy = egl.GetDisplay(nullptr);  // EGL_DEFAULT_DISPLAY: ANGLE on Direct3D 11
        EGLint maj = 0, min = 0;
        if (!dpy || !egl.Initialize(dpy, &maj, &min)) { why = "eglInitialize failed"; return false; }
        egl.BindAPI(0x30A0);  // EGL_OPENGL_ES_API
        const EGLint cfg_attr[] = {0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8,  // R G B A
                                   0x3040, 0x40,                               // RENDERABLE_TYPE: ES3
                                   0x3033, 0x4,                                // SURFACE_TYPE: WINDOW
                                   0x3038};
        EGLint n = 0;
        if (!egl.ChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1) { why = "no GLES 3 config"; return false; }
        surf = egl.CreateWindowSurface(dpy, cfg, wnd, nullptr);
        const EGLint ctx_attr[] = {0x3098, 3, 0x3038};  // CONTEXT_CLIENT_VERSION 3
        ctx = egl.CreateContext(dpy, cfg, nullptr, ctx_attr);
        if (!surf || !ctx || !egl.MakeCurrent(dpy, surf, surf, ctx)) {
            char b[64];
            snprintf(b, sizeof b, "EGL surface/context failed (0x%x)", egl.GetError());
            why = b;
            return false;
        }
        egl.SwapInterval(dpy, 0);  // the game paces itself; never block the ring on vsync
        logf("[display] %s / %s\n", reinterpret_cast<const char*>(gl.GetString(0x1F01)),
             reinterpret_cast<const char*>(gl.GetString(0x1F02)));
        fbo_screen = make_target(tex_screen);
        map_fbo[0] = fbo_screen;
        gl.BindFramebuffer(0x8D40, fbo_screen);
        return true;
    }

    void run() {
        perf::name_this_thread(L"host screen");
        std::string why;
        if (!load_gl(why) || !open_window(why)) {
            logf("[display] no screen: %s\n", why.c_str());
            hdr->host_error = 1;
            if (wnd) DestroyWindow(wnd);
            return;
        }
        hdr->host_ready = 1;
        if (g_display_splash && splash.init(fb_w, fb_h)) {
            const u64 t0 = mono_ns();
            splash_hold_until = t0 + SPLASH_HOLD_NS;
            splash_until = splash_hold_until + SPLASH_FADE_NS;
            show_splash(1.f);
            logf("[display] splash %.1fs hold + %.1fs fade\n", SPLASH_HOLD_NS / 1e9, SPLASH_FADE_NS / 1e9);
        }
        std::vector<u8> payload(ring_bytes / 2 + 64);
        int idle = 0;
        u64 last_frames = 0;
        u64 last_report = mono_ns();
        u64 last_splash = 0;
        u64 perf_bytes = 0, perf_cmds = 0, perf_waited = 0;  // since the last swap (the monitor's frame record)
        if (!g_display_shot.empty()) plan_presses(shot_at - u64(g_display_shot_at * 1e9));
        for (;;) {
            run_presses();
            poll_ctl();
            const u64 head = hdr->head, tail = hdr->tail;
            if (head < tail || head - tail > ring_bytes) {
                logf("[display] ring counters out of order (head %llu tail %llu): resync\n", head, tail);
                hdr->tail = head;
                continue;
            }
            struct { u32 op, len; } c;
            if (head - tail < sizeof c) {
                const u64 w0 = mono_ns();
                if (!pump()) return;
                if (splash_active()) {
                    const u64 now = mono_ns();
                    // ~30 Hz during fade so the dissolve stays smooth while waiting on the ring
                    if (now - last_splash >= 33000000ULL) {
                        show_splash(splash_alpha());
                        last_splash = now;
                    }
                } else if (splash_until) {
                    splash_until = 0;
                    splash_hold_until = 0;
                }
                sleep_ns(++idle > 16 ? 2000000 : 200000);
                waited_ns += mono_ns() - w0;
                continue;
            }
            ring_get(tail, &c, sizeof c);
            if (c.op >= OP_MAX || c.len > ring_bytes / 2) {
                logf("[display] impossible command (op %u len %u): resync\n", c.op, c.len);
                hdr->tail = head;
                continue;
            }
            const u32 adv = u32(sizeof c) + ((c.len + 7u) & ~7u);
            if (head - tail < adv) {
                const u64 w0 = mono_ns();
                sleep_ns(200000);
                waited_ns += mono_ns() - w0;
                continue;
            }
            idle = 0;
            if (c.len) ring_get(tail + sizeof c, payload.data(), c.len);
            dispatch(c.op, payload.data(), c.len);
            hdr->tail = tail + adv;
            perf_bytes += adv;
            perf_cmds++;
            if (c.op == OP_SWAP) {
                if (perf::g_on) {
                    perf::frame(u32(std::min<u64>(perf_bytes, 0xffffffffu)), u32(perf_cmds), waited_ns - perf_waited);
                    perf_bytes = perf_cmds = 0;
                    perf_waited = waited_ns;
                }
                if (!pump()) return;
                const u64 now = mono_ns();
                if (now - last_report >= 10000000000ULL) {
                    if (g_verbose)
                        logf("[display] %.1f fps (%llu frames)%s\n", (frames - last_frames) * 1e9 / double(now - last_report),
                             frames, skipped_draws ? " - some draws skipped (attribute without a buffer)" : "");
                    last_frames = frames;
                    last_report = now;
                }
            }
        }
    }
};
}  // namespace

// Create the ring file in the writable layer and start the screen thread.
bool start_display(const std::wstring& ring_path, int fb_w, int fb_h, u32 ring_mb) {
    const u64 total = PADGL_HDR_BYTES + (u64(ring_mb) << 20);
    HANDLE f = CreateFileW(ring_path.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        logf("[display] cannot create the GL ring (%lu)\n", GetLastError());
        return false;
    }
    LARGE_INTEGER sz;
    sz.QuadPart = s64(total);
    SetFilePointerEx(f, sz, nullptr, FILE_BEGIN);
    SetEndOfFile(f);
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READWRITE, 0, 0, nullptr);
    void* v = m ? MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 0) : nullptr;
    if (m) CloseHandle(m);
    CloseHandle(f);
    if (!v) {
        logf("[display] cannot map the GL ring (%lu)\n", GetLastError());
        return false;
    }
    auto* r = new Renderer(fb_w, fb_h);
    r->hdr = static_cast<PadglHdr*>(v);
    r->ring = static_cast<u8*>(v) + PADGL_HDR_BYTES;
    r->ring_bytes = ring_mb << 20;
    memset(v, 0, sizeof(PadglHdr));
    r->hdr->ring_bytes = r->ring_bytes;
    r->hdr->fb_w = u32(fb_w);
    r->hdr->fb_h = u32(fb_h);
    r->hdr->version = PADGL_VERSION;
    MemoryBarrier();
    r->hdr->magic = PADGL_MAGIC;
    std::thread([r] { r->run(); }).detach();
    return true;
}
}  // namespace unspike
