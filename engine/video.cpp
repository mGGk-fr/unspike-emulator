// video.cpp - the host half of the video bridge: decodes the game's clips with
// FFmpeg (on the GPU through D3D11VA when it can: see Gpu below) into the
// padvid block that the guest half (spike2-vpx's gstvid.c in hwshim.so, MIT,
// (c) A. J. Bergh) reads.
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
#include "perf.h"
#include "unspike.h"

#include <d3d11.h>
#include <dxgi.h>
#include <objbase.h>
#include <winioctl.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

#include <atomic>
#include <algorithm>
#include <cstdio>
#include <mutex>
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
bool g_reopen;  // UNSPIKE_VIDEO_REOPEN=1: reopen the clip on every request, as before 1.0.2

Shm* shm() { return reinterpret_cast<Shm*>(g_base); }
u32 get(volatile u32& f) { return f; }
void put(volatile u32& f, u32 v) { MemoryBarrier(); f = v; }

// The GPU decoder: one D3D11VA device for all the channels, made at the first
// clip. FFmpeg's H.264 decoder decodes on it when the codec is given the
// device; frames come back as D3D11 textures and are copied to memory
// (Clip::present). Any failure falls back to the software decoder, per clip;
// after 3 the GPU is left alone for the session. UNSPIKE_VIDEO_HW=0 never
// tries it. This uses the graphics driver, not the Windows media pack.
struct Gpu {
    std::mutex mu;
    bool tried = false;
    AVBufferRef* dev = nullptr;
    std::atomic<int> fails{0};
} g_gpu;

AVBufferRef* gpu_device() {
    std::lock_guard<std::mutex> lk(g_gpu.mu);
    if (!g_gpu.tried) {
        g_gpu.tried = true;
        const char* why = nullptr;
        const char* env = getenv("UNSPIKE_VIDEO_HW");
        if (env && *env == '0') why = "UNSPIKE_VIDEO_HW=0";
        else if (av_hwdevice_ctx_create(&g_gpu.dev, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) < 0)
            why = "no D3D11 video device";
        if (!why) {
            auto* hw = reinterpret_cast<AVHWDeviceContext*>(g_gpu.dev->data);
            auto* d3d = static_cast<AVD3D11VADeviceContext*>(hw->hwctx);
            ID3D10Multithread* mt = nullptr;  // the decoder and the channels share the device
            if (SUCCEEDED(d3d->device->QueryInterface(IID_PPV_ARGS(&mt)))) {
                mt->SetMultithreadProtected(TRUE);
                mt->Release();
            }
            char name[128] = "?";
            IDXGIDevice* dd = nullptr;
            IDXGIAdapter* ad = nullptr;
            DXGI_ADAPTER_DESC desc;
            if (SUCCEEDED(d3d->device->QueryInterface(IID_PPV_ARGS(&dd))) && SUCCEEDED(dd->GetAdapter(&ad)) &&
                SUCCEEDED(ad->GetDesc(&desc)))
                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof name, nullptr, nullptr);
            if (ad) ad->Release();
            if (dd) dd->Release();
            logf("[video] decoder: hardware (%s)\n", name);
        } else {
            av_buffer_unref(&g_gpu.dev);
            logf("[video] decoder: software (%s)\n", why);
        }
    }
    return g_gpu.fails < 3 ? g_gpu.dev : nullptr;
}
void gpu_failed(u32 c, const char* why) {
    const int n = ++g_gpu.fails;
    logf("[video] ch%u GPU decoding failed (%s): software for this clip%s\n", c, why,
         n == 3 ? "; the GPU is not used again this session" : "");
}

static AVPixelFormat hw_format(AVCodecContext*, const AVPixelFormat* list) {
    for (const AVPixelFormat* p = list; *p != AV_PIX_FMT_NONE; ++p)
        if (*p == AV_PIX_FMT_D3D11) return *p;
    return AV_PIX_FMT_NONE;
}

struct MemFile {
    const u8* p = nullptr;
    s64 size = 0;
    s64 pos = 0;
};

static int mem_read(void* opaque, u8* buf, int n) {
    auto* m = static_cast<MemFile*>(opaque);
    if (m->pos >= m->size) return AVERROR_EOF;
    const int take = int(std::min<s64>(n, m->size - m->pos));
    memcpy(buf, m->p + m->pos, size_t(take));
    m->pos += take;
    return take;
}
static s64 mem_seek(void* opaque, s64 off, int whence) {
    auto* m = static_cast<MemFile*>(opaque);
    if (whence == AVSEEK_SIZE) return m->size;
    whence &= ~AVSEEK_FORCE;
    s64 n = m->pos;
    if (whence == SEEK_SET) n = off;
    else if (whence == SEEK_CUR) n += off;
    else if (whence == SEEK_END) n = m->size + off;
    else return AVERROR(EINVAL);
    if (n < 0) return AVERROR(EINVAL);
    m->pos = n;
    return n;
}

// A clip, decoded frame by frame as I420 at its visible size.
class Clip {
public:
    ~Clip() { close(); }
    // gpu: decode on the D3D11VA device, or false for the CPU
    bool open(const std::string& guest_path, u32 start_ms, bool gpu) {
        hw_ = false;
        FilePtr f = g_open(guest_path);
        if (!f) { why_ = "cannot open"; return false; }
        Stat st;
        if (f->fstat(st) || st.size <= 0 || st.size > (1ll << 30)) { why_ = "not a file"; return false; }
        bytes_.resize(size_t(st.size));
        for (s64 off = 0; off < st.size;) {
            const s64 n = f->pread(bytes_.data() + off, u32(std::min<s64>(st.size - off, 1 << 24)), off);
            if (n <= 0) { why_ = "read error"; return false; }
            off += n;
        }
        mem_ = {bytes_.data(), st.size, 0};
        u8* iobuf = static_cast<u8*>(av_malloc(64 * 1024));
        avio_ = avio_alloc_context(iobuf, 64 * 1024, 0, &mem_, mem_read, nullptr, mem_seek);
        fmt_ = avformat_alloc_context();
        if (!iobuf || !avio_ || !fmt_) { why_ = "no byte stream"; return false; }
        fmt_->pb = avio_;
        fmt_->flags |= AVFMT_FLAG_CUSTOM_IO;
        if (avformat_open_input(&fmt_, nullptr, nullptr, nullptr) < 0) {
            fmt_ = nullptr;  // open_input frees a user context, and its pb, on failure
            avio_ = nullptr;
            why_ = "not a media file";
            return false;
        }
        if (avformat_find_stream_info(fmt_, nullptr) < 0) { why_ = "not a media file"; return false; }
        stream_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (stream_ < 0) { why_ = "no video stream"; return false; }
        for (unsigned i = 0; i < fmt_->nb_streams; ++i)
            if (int(i) != stream_) fmt_->streams[i]->discard = AVDISCARD_ALL;
        AVStream* stv = fmt_->streams[stream_];
        const AVCodec* codec = avcodec_find_decoder(stv->codecpar->codec_id);
        if (!codec) { why_ = "no h264 decoder"; return false; }
        dec_ = avcodec_alloc_context3(codec);
        if (!dec_ || avcodec_parameters_to_context(dec_, stv->codecpar) < 0) { why_ = "no h264 decoder"; return false; }
        dec_->pkt_timebase = stv->time_base;
        tb_ = stv->time_base;
        if (gpu) {
            AVBufferRef* dev = gpu_device();
            if (!dev) { why_ = "no D3D11 video device"; return false; }
            dec_->hw_device_ctx = av_buffer_ref(dev);
            dec_->opaque = this;
            dec_->get_format = hw_format;
            dec_->thread_count = 1;
        } else {
            dec_->thread_count = 2;
            dec_->thread_type = FF_THREAD_FRAME;
        }
        // On the GPU, FFmpeg picks D3D11 (hw_format) at the first slice, not here:
        // dec_->pix_fmt is still the stream's yuv420p after open2. A clip the GPU
        // cannot take fails in next() and goes on in software (serve).
        if (avcodec_open2(dec_, codec, nullptr) < 0) { why_ = gpu ? "no GPU output" : "no h264 decoder"; return false; }
        hw_ = gpu;

        w_ = u32(dec_->width) & ~1u;
        h_ = u32(dec_->height) & ~1u;
        if (!w_ || !h_ || w_ > MAX_W || h_ > MAX_H) { why_ = "unsupported size"; return false; }
        AVRational fr = av_guess_frame_rate(fmt_, stv, nullptr);
        if (fr.num <= 0 || fr.den <= 0) { fr.num = 30; fr.den = 1; }
        num_ = u32(fr.num);
        den_ = u32(fr.den);
        if (fmt_->duration > 0)
            nframes_ = u32((fmt_->duration * s64(num_)) / (AV_TIME_BASE * s64(den_)));

        frame_ = av_frame_alloc();
        sw_ = av_frame_alloc();
        pkt_ = av_packet_alloc();
        if (!frame_ || !sw_ || !pkt_) { why_ = "no byte stream"; return false; }
        if (start_ms && !reposition(start_ms)) { why_ = "cannot seek"; return false; }
        return true;
    }
    // the next frame into dst (w*h*3/2 bytes); false at the end of the clip
    bool next(u8* dst) {
        for (;;) {
            const int r = avcodec_receive_frame(dec_, frame_);
            if (r == AVERROR(EAGAIN)) {
                if (!feed()) { hw_error_ = hw_; return false; }
                continue;
            }
            if (r == AVERROR_EOF) return false;
            if (r < 0) { hw_error_ = hw_; return false; }
            const s64 ms = stamp_ms(frame_);
            if (ms >= 0 && ms < s64(skip_ms_)) { av_frame_unref(frame_); continue; }
            if (ms >= 0) floor_ms_ = u32(ms);
            const bool ok = present(frame_, dst);
            av_frame_unref(frame_);
            if (!ok) { hw_error_ = hw_; return false; }
            return true;
        }
    }
    // A new request for this same clip: from start_ms on. The game steps a clip
    // it is syncing to its own clock a few hundred ms ahead at a time (Metallica:
    // every ~320 ms during play); reopening and decoding from the keyframe
    // before each time made every step take 200+ ms, so the game fell further
    // behind and stepped again, at 6 fps. A short step forward reads on from
    // where the decoder is; anything else seeks this reader.
    bool reposition(u32 start_ms) {
        const s64 target = start_ms;
        const s64 half = frame_ms() / 2;
        if (s64(floor_ms_) - half <= target && target - s64(floor_ms_) <= 2000) {
            skip_ms_ = start_ms;
            return true;
        }
        if (tb_.den == 0) return false;
        const s64 pts = av_rescale(target, tb_.den, 1000LL * tb_.num);
        if (av_seek_frame(fmt_, stream_, pts, AVSEEK_FLAG_BACKWARD) < 0) return false;
        avcodec_flush_buffers(dec_);
        draining_ = false;
        skip_ms_ = start_ms;
        floor_ms_ = start_ms;  // the reader starts at the keyframe before; frames before target are skipped
        return true;
    }
    u32 position_ms() const { return floor_ms_; }
    u32 w_ = 0, h_ = 0, num_ = 0, den_ = 0, nframes_ = 0;
    const char* why_ = "";
    bool hw_ = false;        // opened on the GPU
    bool hw_error_ = false;  // next() failed on the GPU: worth reopening in software

private:
    void close() {
        if (stage_) {
            stage_->Release();
            stage_ = nullptr;
        }
        sws_freeContext(sws_);
        sws_ = nullptr;
        av_packet_free(&pkt_);
        av_frame_free(&sw_);
        av_frame_free(&frame_);
        avcodec_free_context(&dec_);
        if (fmt_) {
            avformat_close_input(&fmt_);  // frees the custom AVIO too
            avio_ = nullptr;
        } else if (avio_) {
            av_freep(&avio_->buffer);
            avio_context_free(&avio_);
        }
    }
    bool feed() {
        if (pkt_->size) {
            const int held = avcodec_send_packet(dec_, pkt_);
            if (held == AVERROR(EAGAIN)) return true;
            av_packet_unref(pkt_);
            if (held < 0) return false;
            return true;
        }
        if (draining_) return true;
        for (;;) {
            const int rr = av_read_frame(fmt_, pkt_);
            if (rr < 0) {
                draining_ = true;
                return avcodec_send_packet(dec_, nullptr) >= 0;
            }
            if (pkt_->stream_index != stream_) { av_packet_unref(pkt_); continue; }
            const int sr = avcodec_send_packet(dec_, pkt_);
            if (sr == AVERROR(EAGAIN)) return true;
            av_packet_unref(pkt_);
            if (sr < 0) return false;
            return true;
        }
    }
    s64 stamp_ms(const AVFrame* f) const {
        s64 ts = f->best_effort_timestamp;
        if (ts == AV_NOPTS_VALUE) ts = f->pts;
        if (ts == AV_NOPTS_VALUE || tb_.den == 0) return -1;
        return av_rescale(ts, 1000LL * tb_.num, tb_.den);
    }
    s64 frame_ms() const {
        if (!num_) return 33;
        return std::max<s64>(1, (1000LL * den_ + num_ / 2) / num_);
    }
    // A GPU frame (NV12) copied to memory as I420 through this clip's staging
    // texture. FFmpeg's av_hwframe_transfer_data does the same but waits for
    // the copy in a blocking Map, and the NVIDIA driver spins while it waits:
    // with three clips playing, that cost more CPU than decoding them in
    // software (210 ms/s against 50 here, RTX 4070). Here the wait is a sleep
    // between Maps that do not wait. false: not NV12, or the copy failed.
    bool readback(const AVFrame* f, u8* dst) {
        auto* frames = reinterpret_cast<AVHWFramesContext*>(f->hw_frames_ctx->data);
        auto* d3d = static_cast<AVD3D11VADeviceContext*>(frames->device_ctx->hwctx);
        auto* tex = reinterpret_cast<ID3D11Texture2D*>(f->data[0]);
        const UINT index = UINT(reinterpret_cast<intptr_t>(f->data[1]));
        if (!stage_) {
            D3D11_TEXTURE2D_DESC d;
            tex->GetDesc(&d);
            if (d.Format != DXGI_FORMAT_NV12 || d.Width < w_ || d.Height < h_) return false;
            d.ArraySize = 1;
            d.MipLevels = 1;
            d.Usage = D3D11_USAGE_STAGING;
            d.BindFlags = 0;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            d.MiscFlags = 0;
            if (FAILED(d3d->device->CreateTexture2D(&d, nullptr, &stage_))) return false;
            stage_h_ = d.Height;
        }
        ID3D11DeviceContext* ctx = d3d->device_context;
        d3d->lock(d3d->lock_ctx);
        ctx->CopySubresourceRegion(stage_, 0, 0, 0, 0, tex, index, nullptr);
        ctx->Flush();
        d3d->unlock(d3d->lock_ctx);
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr;
        for (int tries = 0;; ++tries) {  // the copy takes well under a millisecond
            d3d->lock(d3d->lock_ctx);
            hr = ctx->Map(stage_, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
            if (hr != DXGI_ERROR_WAS_STILL_DRAWING || tries == 2000) break;
            d3d->unlock(d3d->lock_ctx);
            sleep_ns(250000);
        }
        if (FAILED(hr)) {
            d3d->unlock(d3d->lock_ctx);
            return false;
        }
        const u8* y = static_cast<const u8*>(m.pData);
        nv12_to_i420(y, int(m.RowPitch), y + size_t(m.RowPitch) * stage_h_, int(m.RowPitch), dst);
        ctx->Unmap(stage_, 0);
        d3d->unlock(d3d->lock_ctx);
        return true;
    }
    bool present(const AVFrame* f, u8* dst) {
        const AVFrame* src = f;
        if (f->format == AV_PIX_FMT_D3D11) {
            if (!no_stage_) {
                if (readback(f, dst)) return true;
                no_stage_ = true;  // the generic copy from now on
            }
            av_frame_unref(sw_);
            if (av_hwframe_transfer_data(sw_, f, 0) < 0) return false;
            src = sw_;
        }
        if (src->format == AV_PIX_FMT_YUV420P) {
            copy_plane(dst, src->data[0], src->linesize[0], w_, h_);
            u8* u = dst + size_t(w_) * h_;
            u8* v = u + size_t(w_ / 2) * (h_ / 2);
            copy_plane(u, src->data[1], src->linesize[1], w_ / 2, h_ / 2);
            copy_plane(v, src->data[2], src->linesize[2], w_ / 2, h_ / 2);
            return true;
        }
        if (src->format == AV_PIX_FMT_NV12) {
            nv12_to_i420(src->data[0], src->linesize[0], src->data[1], src->linesize[1], dst);
            return true;
        }
        sws_ = sws_getCachedContext(sws_, src->width, src->height, AVPixelFormat(src->format), int(w_), int(h_),
                                    AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!sws_) return false;
        u8* planes[3] = {dst, dst + size_t(w_) * h_, dst + size_t(w_) * h_ + size_t(w_ / 2) * (h_ / 2)};
        const int stride[3] = {int(w_), int(w_ / 2), int(w_ / 2)};
        const u8* srcp[4] = {src->data[0], src->data[1], src->data[2], src->data[3]};
        return sws_scale(sws_, srcp, src->linesize, 0, int(h_), planes, stride) > 0;
    }
    static void copy_plane(u8* dst, const u8* src, int pitch, u32 w, u32 h) {
        if (pitch < 0) pitch = -pitch;
        for (u32 y = 0; y < h; ++y) memcpy(dst + size_t(y) * w, src + size_t(y) * pitch, w);
    }
    void nv12_to_i420(const u8* y, int ypitch, const u8* uv, int uvpitch, u8* dst) const {
        copy_plane(dst, y, ypitch, w_, h_);
        u8* U = dst + size_t(w_) * h_;
        u8* V = U + size_t(w_ / 2) * (h_ / 2);
        if (uvpitch < 0) uvpitch = -uvpitch;
        for (u32 row = 0; row < h_ / 2; ++row) {
            const u8* r = uv + size_t(row) * uvpitch;
            u8* u = U + size_t(row) * (w_ / 2);
            u8* v = V + size_t(row) * (w_ / 2);
            for (u32 x = 0; x < w_ / 2; ++x) { u[x] = r[2 * x]; v[x] = r[2 * x + 1]; }
        }
    }

    std::vector<u8> bytes_;
    MemFile mem_;
    AVFormatContext* fmt_ = nullptr;
    AVIOContext* avio_ = nullptr;
    AVCodecContext* dec_ = nullptr;
    AVFrame* frame_ = nullptr;
    AVFrame* sw_ = nullptr;
    AVPacket* pkt_ = nullptr;
    SwsContext* sws_ = nullptr;
    ID3D11Texture2D* stage_ = nullptr;  // readback's copy of a GPU frame
    u32 stage_h_ = 0;
    bool no_stage_ = false;  // readback cannot: av_hwframe_transfer_data instead
    AVRational tb_{};
    int stream_ = -1;
    u32 skip_ms_ = 0;
    u32 floor_ms_ = 0;
    bool draining_ = false;
};

// Each channel keeps its last clip open, so the game's steps through a clip
// it is already playing (and its restarts of a looping one) need no reopen.
struct Open {
    std::string path;
    std::unique_ptr<Clip> clip;
    std::vector<u8> frame;
    u64 idle_since = 0;
};
Open g_clips[CHANNELS];

// Opens o's clip at path from at_ms: on the GPU when there is one, else (or
// when that fails while software works) in software.
bool open_clip(u32 c, Open& o, const char* path, u32 at_ms, bool software) {
    o.clip.reset();  // the old decoder goes before the new one comes
    o.path = path;
    const bool try_gpu = !software && gpu_device() != nullptr;
    o.clip = std::make_unique<Clip>();
    if (try_gpu) {
        if (o.clip->open(path, at_ms, true)) return true;
        const char* why = o.clip->why_;
        o.clip = std::make_unique<Clip>();
        if (!o.clip->open(path, at_ms, false)) return false;  // not the GPU's fault
        gpu_failed(c, why);
        return true;
    }
    return o.clip->open(path, at_ms, false);
}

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
    Open& o = g_clips[c];
    const bool reused = !g_reopen && o.clip && o.path == path && o.clip->reposition(start_ms);
    if (!reused && !open_clip(c, o, path, start_ms, false)) {
        logf("[video] ch%u %s: %s\n", c, path, o.clip->why_);
        o.clip.reset();
        put(ch.status, ERR);
        put(ch.ack_gen, gen);
        return;
    }
    Clip* clip = o.clip.get();
    const u32 fb = clip->w_ * clip->h_ * 3 / 2;
    put(ch.width, clip->w_);
    put(ch.height, clip->h_);
    put(ch.nframes, clip->nframes_);
    put(ch.fps_num, clip->num_);
    put(ch.fps_den, clip->den_);
    put(ch.frame_bytes, fb);
    put(ch.status, OK);
    put(ch.ack_gen, gen);
    // always: a few lines a minute, and what to look at when a wrong clip shows
    const char* tail = strstr(path, "auto_loaded/");
    logf("[video] ch%u %s at %u ms: %s, ready in %.0f ms, %s\n", c, tail ? tail + 12 : path, start_ms,
         reused ? "same clip" : "opened", (mono_ns() - t0) / 1e6, clip->hw_ ? "hw" : "sw");
    if (g_verbose_vid)
        logf("[video] ch%u %ux%u %u frames %.2f fps %s\n", c, clip->w_, clip->h_, clip->nframes_,
             double(clip->num_) / clip->den_, path);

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
    std::vector<u8>& frame = o.frame;  // kept: 1.5 MB of fresh pages a request otherwise
    frame.resize(fb);
    for (u32 produced = 0;;) {
        if (gone()) return;
        if (!clip->next(frame.data())) {
            // the GPU failed mid-clip: the same clip in software, from where it was
            if (clip->hw_error_) {
                const u32 at = clip->position_ms();
                gpu_failed(c, "decode error");
                if (open_clip(c, o, path, at, true) && o.clip->w_ * o.clip->h_ * 3 / 2 == fb) {
                    clip = o.clip.get();
                    continue;
                }
                o.clip.reset();
            }
            put(ch.eos, 1);
            return;
        }
        while (must_wait(produced)) {
            if (gone()) return;
            sleep_ns(2000000);
        }
        if (g_verbose_vid && produced == 30) {  // is the picture there at all
            u64 sum = 0;
            for (u32 i = 0; i < clip->w_ * clip->h_; i += 97) sum += frame[i];
            logf("[video] ch%u frame 30: mean luma %u\n", c, u32(sum / (clip->w_ * clip->h_ / 97 + 1)));
        }
        memcpy(ring0 + size_t(produced % SLOTS) * SLOT_BYTES, frame.data(), fb);
        put(ch.write_idx, ++produced);
    }
}

void chan_loop(u32 c) {
    perf::name_this_thread(L"host video " + std::to_wstring(c));
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Chan& ch = shm()->ch[c];
    u64 hot_until = 0;
    for (;;) {
        const u32 req = get(ch.req_gen);
        if (req == get(ch.ack_gen)) {
            const u64 now = mono_ns();
            Open& o = g_clips[c];  // a clip idle for 10 s gives its decoder's memory back
            if (o.clip && now - o.idle_since > 10000000000ULL) {
                o.clip.reset();
                o.frame = {};
            }
            sleep_ns(now < hot_until ? 1000000 : 10000000);
            continue;
        }
        hot_until = mono_ns() + 250000000ULL;
        serve(c, req, get(ch.read_idx));
        g_clips[c].idle_since = mono_ns();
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
    av_log_set_level(AV_LOG_ERROR);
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
    g_reopen = getenv("UNSPIKE_VIDEO_REOPEN") && *getenv("UNSPIKE_VIDEO_REOPEN") == '1';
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
    logf("[video] decoder ready: %u channels, FFmpeg\n", CHANNELS);
    return true;
}

}  // namespace unspike
