// perf.h - the performance monitor (--perf <file>): once a second, one JSON line
// of what the run cost and where: the screen's frame times and hitches, CPU per
// host thread (guest threads carry the name the game gave them), the busiest
// syscalls, memory, I/O, GPU, JIT churn, and the same process-level numbers for
// Visual Pinball when it runs beside. tools/perf-report.py reads the file.
//
// Off (the default), every hook below is one predictable branch on g_on.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>

namespace unspike::perf {
using u32 = uint32_t;
using u64 = uint64_t;

extern bool g_on;  // set once at start, before any guest thread runs

// starts the sampler thread writing to `path` (one line per second, flushed)
bool start(const std::wstring& path, const std::string& game);

// names the calling host thread (Windows thread description: debuggers and the
// sampler both see it); done whether perf is on or not
void name_this_thread(const std::wstring& name);
void name_thread(void* handle, const std::wstring& name);

// counters
enum Counter {
    INVAL,         // JIT code-cache invalidations (all threads, one per range)
    INVAL_BYTES,
    THR_NEW,       // a guest thread got a new jit (compiles everything again)
    THR_REUSE,     // ... or a pooled one
    ZERO_BYTES,    // madvise(DONTNEED) zeroing
    MMAP_BYTES,    // private anonymous mappings made
    VIEW_BYTES,    // card-image / shared views made
    COUNTERS
};
extern std::atomic<u64> g_ctr[COUNTERS];
inline void count(Counter c, u64 n = 1) {
    if (g_on) g_ctr[c].fetch_add(n, std::memory_order_relaxed);
}

// syscalls: time in the call (wall time: a blocking futex counts its wait)
u64 ticks();
void syscall_done(u32 nr, u64 t0);

// the screen, at each presented frame: the ring bytes and commands it took and
// how long the screen thread waited on the guest since the previous one
void frame(u32 ring_bytes, u32 cmds, u64 waited_ns);

}  // namespace unspike::perf
