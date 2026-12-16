// audio.cpp - the game's sound on the PC's speakers.
//
// The guest has no sound card. spike2-vpx's alsastub.c (in hwshim.so, MIT,
// (c) A. J. Bergh) is the game's libasound: it takes every period the game
// plays on its main card (card 0, sgtl5000main), scales it by the game's own
// volume (the service menu's), and writes it as interleaved s16le to the file
// named by PAD_AUDIO_PLAY - opened O_WRONLY|O_NONBLOCK, written non-blocking,
// a full pipe just drops a period. The rate and channel count go to the file
// named by PAD_AUDIO_FMT ("44100 2") when the game configures the card.
//
// Here PAD_AUDIO_PLAY is /dev/padaudio, a device of our own: opening it hands
// the guest the write end of a byte queue, and a WASAPI thread plays the queue
// on Windows' default output, in shared mode with Windows converting the rate.
//
// LATENCY IS BOUNDED HERE. The game writes at the card's real rate and so does
// the speaker, so whatever backlog a hiccup leaves in the queue would stay as
// permanent lateness (alsastub.c's notes measured multi-second lag with a
// 1 MB pipe). The player keeps at most ~120 ms queued and drops the oldest
// sound beyond that.
#include "perf.h"
#include "unspike.h"

#include <audioclient.h>
#include <mmdeviceapi.h>

#include <cmath>
#include <string_view>
#include <thread>

namespace unspike {
namespace {

struct Queue {
    std::mutex mu;
    std::deque<u8> data;
    static constexpr size_t CAP = 512 * 1024;
    bool open = false;  // a guest end exists
} g_q;

std::wstring g_fmt_path;

// THE VOLUME. alsastub.c scales what it plays by the SGTL5000's gain for the
// game's volume setting: the game writes 192*(v/63)^0.2 for menu step v, and
// the codec makes every step below 192 half a dB quieter. Tuned for the
// cabinet's amplifier, that is -33 dB at the default setting: next to silent on
// a PC. Here the sound is brought to a gain linear in the menu step, (v/63):
// the same at full volume, +15 dB at the default, and still following the
// service menu's Volume +/- buttons. The codec value comes from alsastub's own
// "[alsa] game volume" line on stderr (audio_note_stderr).
std::atomic<float> g_makeup{1.0f};

void set_codec_volume(long val) {
    if (val <= 0) { g_makeup = 1.0f; return; }  // muted by the game already
    const double codec = pow(10.0, (val - 192) * 0.5 / 20.0);
    const double want = pow(val / 192.0, 5.0);  // v/63
    g_makeup = float(std::min(16.0, want / codec));
}

class AudioSink : public File {
public:
    AudioSink() { std::lock_guard lk(g_q.mu); g_q.open = true; }
    ~AudioSink() override { std::lock_guard lk(g_q.mu); g_q.open = false; }
    s64 write(const void* b, u32 n) override {
        std::lock_guard lk(g_q.mu);
        const size_t room = Queue::CAP - g_q.data.size();
        if (!room) return -L_EAGAIN;  // the player is behind: alsastub drops the period
        const u32 k = u32(std::min<size_t>(room, n));
        const u8* p = static_cast<const u8*>(b);
        g_q.data.insert(g_q.data.end(), p, p + k);
        return k;
    }
    s64 read(void*, u32) override { return -L_EBADF; }
    int fstat(Stat& st) override { st.mode = S_IFIFO_ | 0666; return 0; }
    int poll_events() override { return 4; }
};

// what the game configured: "<rate> <channels>" in the PAD_AUDIO_FMT file
bool read_fmt(u32& rate, u32& ch) {
    HANDLE f = CreateFileW(g_fmt_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    char buf[64] = {};
    DWORD n = 0;
    ReadFile(f, buf, sizeof buf - 1, &n, nullptr);
    CloseHandle(f);
    unsigned r = 0, c = 0;
    if (sscanf(buf, "%u %u", &r, &c) != 2 || r < 8000 || r > 192000 || c < 1 || c > 8) return false;
    rate = r;
    ch = c;
    return true;
}

template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

// One playback session: until the device goes away or the format changes.
void play_session(u32 rate, u32 ch) {
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* ac = nullptr;
    IAudioRenderClient* rc = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
    if (SUCCEEDED(hr)) hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
    if (SUCCEEDED(hr)) hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&ac));
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = WORD(ch);
    wf.nSamplesPerSec = rate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = WORD(ch * 2);
    wf.nAvgBytesPerSec = rate * wf.nBlockAlign;
    if (SUCCEEDED(hr))
        hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED,
                            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                            1000000 /* 100 ms, in 100 ns */, 0, &wf, nullptr);
    UINT32 cap = 0;
    if (SUCCEEDED(hr)) hr = ac->GetBufferSize(&cap);
    if (SUCCEEDED(hr)) hr = ac->GetService(IID_PPV_ARGS(&rc));
    if (SUCCEEDED(hr)) hr = ac->Start();
    if (FAILED(hr)) {
        static int said;
        if (said++ < 3) logf("[audio] no sound output (0x%08lx): retrying in a moment\n", hr);
        release(rc); release(ac); release(dev); release(en);
        sleep_ns(2000000000ULL);
        return;
    }
    logf("[audio] playing %u Hz x %u ch on the default output\n", rate, ch);

    const u32 frame = ch * 2;
    const size_t keep = size_t(rate) * frame * 120 / 1000;   // most the queue may hold
    const size_t trim_to = size_t(rate) * frame * 60 / 1000;  // what is left after a trim
    const UINT32 target = std::min<UINT32>(cap, rate * 50 / 1000);  // ~50 ms in the device
    u64 next_fmt_check = mono_ns() + 500000000ULL;
    for (;;) {
        sleep_ns(5000000);
        if (mono_ns() > next_fmt_check) {  // the game reconfigured its card
            next_fmt_check = mono_ns() + 500000000ULL;
            u32 r2, c2;
            if (read_fmt(r2, c2) && (r2 != rate || c2 != ch)) break;
        }
        UINT32 pad = 0;
        if (FAILED(ac->GetCurrentPadding(&pad))) break;  // device gone (unplugged, changed)
        if (pad >= target) continue;
        const UINT32 want = target - pad;
        BYTE* out = nullptr;
        if (FAILED(rc->GetBuffer(want, &out))) break;
        size_t got = 0;
        {
            std::lock_guard lk(g_q.mu);
            if (g_q.data.size() > keep) {  // late: drop the oldest, whole frames
                const size_t drop = (g_q.data.size() - trim_to) / frame * frame;
                g_q.data.erase(g_q.data.begin(), g_q.data.begin() + drop);
            }
            got = std::min<size_t>(g_q.data.size() / frame, want) * frame;
            std::copy_n(g_q.data.begin(), got, out);
            g_q.data.erase(g_q.data.begin(), g_q.data.begin() + got);
        }
        {  // two level reports early on: proof that sound reaches the speaker
            static int reports;
            static u64 t_rep = mono_ns() + 8000000000ULL;
            static int peak;
            const short* s = reinterpret_cast<const short*>(out);
            const float m = g_makeup;
            for (size_t i = 0; i < got / 2; i++) peak = std::max(peak, int(std::min(32767.f, std::abs(s[i] * m))));
            if (reports < 2 && mono_ns() > t_rep) {
                reports++;
                t_rep = mono_ns() + 20000000000ULL;
                logf("[audio] level: peak %.1f dBFS over the last seconds\n",
                     peak ? 20.0 * log10(peak / 32768.0) : -99.0);
                peak = 0;
            }
        }
        if (const float m = g_makeup; m != 1.0f) {
            short* s = reinterpret_cast<short*>(out);
            for (size_t i = 0; i < got / 2; i++) {
                const float v = s[i] * m;
                s[i] = short(v > 32767.f ? 32767 : v < -32768.f ? -32768 : v);
            }
        }
        if (got < size_t(want) * frame) memset(out + got, 0, size_t(want) * frame - got);  // silence, not a click
        rc->ReleaseBuffer(want, 0);
    }
    ac->Stop();
    release(rc); release(ac); release(dev); release(en);
}

void player() {
    perf::name_this_thread(L"host audio");
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        u32 rate = 0, ch = 0;
        bool has_data;
        {
            std::lock_guard lk(g_q.mu);
            has_data = !g_q.data.empty();
        }
        if (!has_data || !read_fmt(rate, ch)) {  // nothing to play yet
            sleep_ns(20000000);
            continue;
        }
        play_session(rate, ch);
    }
}

}  // namespace

// Sees every write to the guest's stderr: picks out alsastub's line for the
// played card's volume, "[alsa] game volume: "PCM" on card #0 = 126/192 ...".
void audio_note_stderr(const void* b, u32 n) {
    static const char key[] = "[alsa] game volume: \"PCM\" on card #0 = ";
    const std::string_view s(static_cast<const char*>(b), n);
    const size_t at = s.find(key);
    if (at == std::string_view::npos) return;
    const long val = strtol(std::string(s.substr(at + sizeof key - 1, 8)).c_str(), nullptr, 10);
    set_codec_volume(val);
    logf("[audio] game volume %ld/192: played at %+.1f dB\n", val,
         val > 0 ? 20.0 * log10(pow(val / 192.0, 5.0)) : -99.0);
}

// Makes /dev/padaudio the guest's sound output and starts the player.
// fmt_host_path is where the guest's PAD_AUDIO_FMT file lands on the host.
void start_audio(Vfs& vfs, const std::wstring& fmt_host_path) {
    g_fmt_path = fmt_host_path;
    vfs.dev_hooks["/dev/padaudio"] = [] { return FilePtr(std::make_shared<AudioSink>()); };
    std::thread(player).detach();
}

}  // namespace unspike
