// video.cpp - the host half of the video bridge: decodes the game's clips with
// Windows' own H.264 decoder (Media Foundation) into the padvid block that the
// guest half (spike2-vpx's gstvid.c in hwshim.so, MIT, (c) A. J. Bergh) reads.
//
// The game plays its videos through GStreamer, filesrc -> qtdemux -> vpudec,
// and vpudec needs the i.MX6's VPU. gstvid.c answers the pipeline's questions
// in the guest and hands the game frames that already sit in a shared ring;
// this file is what fills the ring. It follows the protocol of padvid.h v3
// (and of spike2-vpx's padvidhost.py, the WSL decoder it replaces here):
//
//   - eight channels, one per guest pipeline, each served by its own thread;
//   - a request is path[] + start_ms[c] + a req_gen bump; the host resets the
//     ring indexes, probes the clip, publishes its size and frame rate,
//     sets status and copies req_gen into ack_gen;
//   - then it decodes ahead into the channel's 4 slots (single producer: it
//     only ever advances write_idx), at most SLOTS-1 ahead of read_idx, until
//     the guest stops (playing = 0), asks again (req_gen moves) or the clip
//     ends (eos = 1).
//
// Clips are plain MP4 files in the game's partition, read through the guest's
// own file system, so nothing is extracted to disk. The screen (display.cpp)
// reads frames straight out of the ring too: the GL bridge names a ring offset
// instead of copying 1.5 MB of pixels through the GL ring (video_ring()).
#include "unspike.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>
#include <shlwapi.h>
#include <winioctl.h>

#include <atomic>
#include <thread>

namespace unspike {
namespace {

constexpr u32 MAGIC = 0x56444150u, VERSION = 3, CHANNELS = 8, SLOTS = 4;
constexpr u32 MAX_W = 1920, MAX_H = 1088, SLOT_BYTES = MAX_W * MAX_H * 3 / 2;
constexpr u32 HDR = 8192, PATH_MAX_ = 512;
constexpr u64 TOTAL = HDR + u64(CHANNELS) * SLOTS * SLOT_BYTES;
enum : u32 { IDLE = 0, OK = 1, ERR = 2 };

// padvid.h's struct padvid_chan: 13 u32 then the path
struct Chan {
    u32 req_gen, ack_gen, status;
    u32 width, height, nframes, fps_num, fps_den, frame_bytes;
    u32 write_idx, read_idx, playing, eos;
    char path[PATH_MAX_];
};
struct Shm {
    u32 magic, version, host_alive;
    Chan ch[CHANNELS];
    u32 start_ms[CHANNELS];
};
static_assert(sizeof(Chan) == 564 && sizeof(Shm) <= HDR, "padvid.h layout");

u8* g_base;  // the whole block
std::function<FilePtr(const std::string&)> g_open;
bool g_verbose_vid;

Shm* shm() { return reinterpret_cast<Shm*>(g_base); }
u32 get(volatile u32& f) { return f; }
void put(volatile u32& f, u32 v) { MemoryBarrier(); f = v; }

template <class T> struct Com {  // a minimal COM pointer
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

// A clip, decoded frame by frame as I420 at its visible size.
class Clip {
public:
    bool open(const std::string& guest_path, u32 start_ms) {
        FilePtr f = g_open(guest_path);
        if (!f) { why_ = "cannot open"; return false; }
        Stat st;
        if (f->fstat(st) || st.size <= 0 || st.size > (1ll << 30)) { why_ = "not a file"; return false; }
        std::vector<u8> data(size_t(st.size));
        for (s64 off = 0; off < st.size;) {
            const s64 n = f->pread(data.data() + off, u32(std::min<s64>(st.size - off, 1 << 24)), off);
            if (n <= 0) { why_ = "read error"; return false; }
            off += n;
        }
        Com<IStream> is;
        is.p = SHCreateMemStream(data.data(), UINT(data.size()));
        Com<IMFByteStream> bs;
        if (!is || FAILED(MFCreateMFByteStreamOnStream(is.p, &bs))) { why_ = "no byte stream"; return false; }
        if (bs) {  // a hint for the source resolver: these are MP4 files
            Com<IMFAttributes> ba;
            if (SUCCEEDED(bs->QueryInterface(IID_PPV_ARGS(&ba)))) ba->SetString(MF_BYTESTREAM_CONTENT_TYPE, L"video/mp4");
        }
        Com<IMFAttributes> attr;
        MFCreateAttributes(&attr, 2);
        attr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);  // any decoder output -> NV12
        if (FAILED(MFCreateSourceReaderFromByteStream(bs.p, attr.p, &rd_.p))) { why_ = "not a media file"; return false; }
        rd_->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        rd_->SetStreamSelection(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);

        Com<IMFMediaType> native;
        if (FAILED(rd_->GetNativeMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &native))) {
            why_ = "no video stream";
            return false;
        }
        UINT32 w = 0, h = 0, num = 0, den = 0;
        MFGetAttributeSize(native.p, MF_MT_FRAME_SIZE, &w, &h);
        MFVideoArea ap{};
        if (SUCCEEDED(native->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&ap), sizeof ap,
                                      nullptr)) && ap.Area.cx > 0 && ap.Area.cy > 0) {
            w = UINT32(ap.Area.cx);
            h = UINT32(ap.Area.cy);
        }
        MFGetAttributeRatio(native.p, MF_MT_FRAME_RATE, &num, &den);
        if (!num || !den) { num = 30; den = 1; }
        w &= ~1u;
        h &= ~1u;
        if (!w || !h || w > MAX_W || h > MAX_H) { why_ = "unsupported size"; return false; }
        w_ = w; h_ = h; num_ = num; den_ = den;

        Com<IMFMediaType> want;
        MFCreateMediaType(&want);
        want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        if (FAILED(rd_->SetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, want.p))) {
            why_ = "no NV12 decoder output";
            return false;
        }
        read_type();

        PROPVARIANT dur;
        PropVariantInit(&dur);
        if (SUCCEEDED(rd_->GetPresentationAttribute(DWORD(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &dur)) &&
            dur.vt == VT_UI8)
            nframes_ = u32((dur.uhVal.QuadPart * num + u64(den) * 5000000) / (u64(den) * 10000000));
        PropVariantClear(&dur);

        if (start_ms) {  // to the keyframe before; frames before the time are skipped
            PROPVARIANT pos;
            InitPropVariantFromInt64(s64(start_ms) * 10000, &pos);
            rd_->SetCurrentPosition(GUID_NULL, pos);
            PropVariantClear(&pos);
            skip_until_ = s64(start_ms) * 10000 - 5000;
        }
        return true;
    }
    // the next frame into dst (w*h*3/2 bytes); false at the end of the clip
    bool next(u8* dst) {
        for (;;) {
            DWORD fl = 0;
            LONGLONG ts = 0;
            Com<IMFSample> s;
            if (FAILED(rd_->ReadSample(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr, &fl, &ts, &s)))
                return false;
            if (fl & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) read_type();
            if (fl & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) return false;
            if (!s || ts < skip_until_) continue;
            Com<IMFMediaBuffer> b;
            if (FAILED(s->GetBufferByIndex(0, &b))) return false;
            Com<IMF2DBuffer> b2;
            BYTE* p = nullptr;
            LONG pitch = 0;
            DWORD len = 0;
            bool locked2d = SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(&b2))) && SUCCEEDED(b2->Lock2D(&p, &pitch));
            if (!locked2d) {
                if (FAILED(b->Lock(&p, nullptr, &len))) return false;
                pitch = stride_;
            }
            nv12_to_i420(p, pitch, dst);
            if (locked2d) b2->Unlock2D();
            else b->Unlock();
            return true;
        }
    }
    u32 w_ = 0, h_ = 0, num_ = 0, den_ = 0, nframes_ = 0;
    const char* why_ = "";

private:
    void read_type() {
        Com<IMFMediaType> t;
        if (FAILED(rd_->GetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &t))) return;
        UINT32 fw = 0, fh = 0;
        MFGetAttributeSize(t.p, MF_MT_FRAME_SIZE, &fw, &fh);
        plane_h_ = std::max(fh, h_);  // the decoder's rows, padded (1080 -> 1088)
        stride_ = LONG(MFGetAttributeUINT32(t.p, MF_MT_DEFAULT_STRIDE, fw));
        if (stride_ <= 0) stride_ = LONG(fw);
    }
    void nv12_to_i420(const u8* src, LONG pitch, u8* dst) const {
        const u32 w = w_, h = h_;
        for (u32 y = 0; y < h; y++) memcpy(dst + size_t(y) * w, src + size_t(y) * pitch, w);
        const u8* uv = src + size_t(pitch) * plane_h_;
        u8* U = dst + size_t(w) * h;
        u8* V = U + size_t(w / 2) * (h / 2);
        for (u32 y = 0; y < h / 2; y++) {
            const u8* r = uv + size_t(y) * pitch;
            u8* u = U + size_t(y) * (w / 2);
            u8* v = V + size_t(y) * (w / 2);
            for (u32 x = 0; x < w / 2; x++) { u[x] = r[2 * x]; v[x] = r[2 * x + 1]; }
        }
    }
    Com<IMFSourceReader> rd_;
    u32 plane_h_ = 0;
    LONG stride_ = 0;
    s64 skip_until_ = 0;
};

// Serves one request until the guest stops, asks again, or the clip ends.
void serve(u32 c, u32 gen, u32 old_read) {
    Chan& ch = shm()->ch[c];
    char path[PATH_MAX_ + 1];
    memcpy(path, const_cast<const char*>(ch.path), PATH_MAX_);
    path[PATH_MAX_] = 0;
    const u32 start_ms = get(shm()->start_ms[c]);
    put(ch.write_idx, 0);
    put(ch.read_idx, 0);
    put(ch.eos, 0);
    const u64 t0 = mono_ns();
    Clip clip;
    if (!clip.open(path, start_ms)) {
        logf("[video] ch%u %s: %s\n", c, path, clip.why_);
        put(ch.status, ERR);
        put(ch.ack_gen, gen);
        return;
    }
    const u32 fb = clip.w_ * clip.h_ * 3 / 2;
    put(ch.width, clip.w_);
    put(ch.height, clip.h_);
    put(ch.nframes, clip.nframes_);
    put(ch.fps_num, clip.num_);
    put(ch.fps_den, clip.den_);
    put(ch.frame_bytes, fb);
    put(ch.status, OK);
    put(ch.ack_gen, gen);
    if (g_verbose_vid)
        logf("[video] ch%u %ux%u %u frames %.2f fps (ready in %.0f ms) %s%s\n", c, clip.w_, clip.h_, clip.nframes_,
             double(clip.num_) / clip.den_, (mono_ns() - t0) / 1e6, path, start_ms ? " (seek)" : "");

    u8* ring0 = g_base + HDR + size_t(c) * SLOTS * SLOT_BYTES;
    // The slot the game was showing before this request: not overwritten for
    // a moment, so the screen does not show half a new frame in it.
    const u32 guard = old_read ? (old_read - 1) % SLOTS : ~0u;
    const u64 guard_end = mono_ns() + 400000000ULL;
    auto gone = [&] { return get(ch.req_gen) != gen || !get(ch.playing); };
    auto must_wait = [&](u32 produced) {
        u32 r = get(ch.read_idx);
        if (r > produced) r = 0;  // stale: a read_idx from before the reset
        if (produced - r >= SLOTS - 1) return true;  // one slot apart from the frame on screen
        return guard != ~0u && produced && r == 0 && produced % SLOTS == guard && mono_ns() < guard_end;
    };
    std::vector<u8> frame(fb);
    for (u32 produced = 0;;) {
        if (gone()) return;
        if (!clip.next(frame.data())) { put(ch.eos, 1); return; }
        while (must_wait(produced)) {
            if (gone()) return;
            sleep_ns(2000000);
        }
        if (g_verbose_vid && produced == 30) {  // is the picture there at all
            u64 sum = 0;
            for (u32 i = 0; i < clip.w_ * clip.h_; i += 97) sum += frame[i];
            logf("[video] ch%u frame 30: mean luma %u\n", c, u32(sum / (clip.w_ * clip.h_ / 97 + 1)));
        }
        memcpy(ring0 + size_t(produced % SLOTS) * SLOT_BYTES, frame.data(), fb);
        put(ch.write_idx, ++produced);
    }
}

void chan_loop(u32 c) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Chan& ch = shm()->ch[c];
    u64 hot_until = 0;
    for (;;) {
        const u32 req = get(ch.req_gen);
        if (req == get(ch.ack_gen)) {
            sleep_ns(mono_ns() < hot_until ? 1000000 : 10000000);
            continue;
        }
        hot_until = mono_ns() + 250000000ULL;
        serve(c, req, get(ch.read_idx));
    }
}

}  // namespace

// The block's ring part (what the GL bridge's ring offsets count from), or
// null when there is no video bridge.
const u8* video_ring() { return g_base ? g_base + HDR : nullptr; }
u64 video_ring_bytes() { return g_base ? TOTAL - HDR : 0; }

// Creates the padvid block at host_path and starts serving it. open_clip
// opens a guest path (relative ones from the game's directory).
bool start_video(const std::wstring& host_path, std::function<FilePtr(const std::string&)> open_clip) {
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
        logf("[video] Media Foundation is not available: no video\n");
        return false;
    }
    HANDLE f = CreateFileW(host_path.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        logf("[video] cannot create the video block (%lu)\n", GetLastError());
        return false;
    }
    DWORD ret;
    DeviceIoControl(f, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &ret, nullptr);  // 100 MB, mostly never written
    LARGE_INTEGER sz;
    sz.QuadPart = s64(TOTAL);
    SetFilePointerEx(f, sz, nullptr, FILE_BEGIN);
    SetEndOfFile(f);
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READWRITE, 0, 0, nullptr);
    void* v = m ? MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 0) : nullptr;
    if (m) CloseHandle(m);
    CloseHandle(f);
    if (!v) {
        logf("[video] cannot map the video block (%lu)\n", GetLastError());
        return false;
    }
    g_base = static_cast<u8*>(v);
    g_open = std::move(open_clip);
    g_verbose_vid = g_verbose > 0 || getenv("UNSPIKE_VIDEO_LOG");
    memset(g_base, 0, HDR);
    shm()->version = VERSION;
    MemoryBarrier();
    shm()->magic = MAGIC;  // last: the guest checks it to attach
    for (u32 c = 0; c < CHANNELS; c++) std::thread(chan_loop, c).detach();
    std::thread([] {
        for (u32 beat = 1;; beat++) {
            put(shm()->host_alive, beat);
            sleep_ns(10000000);
        }
    }).detach();
    logf("[video] decoder ready: %u channels, Media Foundation\n", CHANNELS);
    return true;
}

}  // namespace unspike
