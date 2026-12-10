// timer.cpp - POSIX timers (timer_create & co.) and synchronous signal
// delivery to threads waiting in rt_sigtimedwait.
//
// glibc implements SIGEV_THREAD timers with a helper thread that blocks in
// sigwaitinfo() for SIGTIMER and starts a new thread per expiry; the kernel
// side it needs is a timer that queues SIGTIMER to that helper thread
// (SIGEV_THREAD_ID). That is all done here without asynchronous signals.
#include <windows.h>

#include <chrono>
#include <thread>

#include "perf.h"
#include "unspike.h"

namespace unspike {
enum { SIGEV_SIGNAL_ = 0, SIGEV_NONE_ = 1, SIGEV_THREAD_ID_ = 4, SI_TIMER_ = -2 };

struct PTimer {
    int clock = 1, notify = SIGEV_SIGNAL_, signo = 14;
    u32 value = 0, tid = 0;
    bool armed = false;
    u64 next = 0, interval = 0;  // monotonic ns
    u32 overrun = 0;
};

struct Timers {
    Process& p;
    std::mutex mu;
    std::map<int, PTimer> t;
    int next_id = 0;
    HANDLE wt, ev;
    explicit Timers(Process& proc) : p(proc) {
        wt = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        std::thread([this] { loop(); }).detach();
    }
    void loop() {
        perf::name_this_thread(L"host timers");
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        for (;;) {
            std::vector<std::pair<PTimer, int>> fire;
            u64 earliest = ~0ULL;
            {
                std::lock_guard lk(mu);
                const u64 now = mono_ns();
                for (auto& [id, x] : t) {
                    if (!x.armed) continue;
                    if (x.next <= now) {
                        if (x.interval) {
                            const u64 missed = (now - x.next) / x.interval;
                            x.overrun = u32(missed);
                            x.next += (missed + 1) * x.interval;
                        } else {
                            x.armed = false;
                            x.overrun = 0;
                        }
                        fire.push_back({x, id});
                    }
                    if (x.armed) earliest = std::min(earliest, x.next);
                }
            }
            for (auto& [x, id] : fire) {
                if (x.notify == SIGEV_NONE_) continue;
                SigInfo si;
                si.signo = x.signo;
                si.code = SI_TIMER_;
                si.a = id;
                si.b = s32(x.overrun);
                si.value = x.value;
                if (!p.post_signal((x.notify & SIGEV_THREAD_ID_) ? x.tid : 0, si) && g_verbose)
                    logf("[unspike] timer %d: no thread to take signal %d\n", id, x.signo);
            }
            if (earliest == ~0ULL) {
                WaitForSingleObject(ev, INFINITE);
                continue;
            }
            const s64 d = s64(earliest) - s64(mono_ns());
            if (d <= 0) continue;
            LARGE_INTEGER due;
            due.QuadPart = -std::max<s64>(1, d / 100);
            SetWaitableTimer(wt, &due, 0, nullptr, nullptr, FALSE);
            HANDLE hs[2] = {wt, ev};
            WaitForMultipleObjects(2, hs, FALSE, INFINITE);
        }
    }
};

bool Process::post_signal(u32 tid, const SigInfo& si) {
    std::lock_guard lk(thr_mu);
    Thread* target = nullptr;
    if (tid) {
        auto it = threads.find(tid);
        if (it != threads.end()) target = it->second;
    } else {
        // process-directed: a thread waiting for it, else one not blocking it
        for (auto& [id, th] : threads)
            if (th->waiting_set & (1ULL << (si.signo - 1))) { target = th; break; }
        if (!target)
            for (auto& [id, th] : threads)
                if (!(th->sigmask & (1ULL << (si.signo - 1)))) { target = th; break; }
    }
    if (!target) return false;
    {
        std::lock_guard sl(target->sig_mu);
        target->pending.push_back(si);
    }
    target->sig_cv.notify_all();
    if (!(target->waiting_set & (1ULL << (si.signo - 1))) && !(target->sigmask & (1ULL << (si.signo - 1))) &&
        sigactions[si.signo].handler > 1 && g_verbose)
        logf("[unspike] signal %d queued for tid %u, which has a handler but is not waiting (asynchronous delivery not supported)\n",
             si.signo, target->tid);
    return true;
}

bool Thread::wait_signal(u64 set, s64 timeout_ns, SigInfo& out) {
    std::unique_lock lk(sig_mu);
    auto pick = [&] {
        for (auto it = pending.begin(); it != pending.end(); ++it)
            if (set & (1ULL << (it->signo - 1))) {
                out = *it;
                pending.erase(it);
                return true;
            }
        return false;
    };
    if (pick() || timeout_ns == 0) return out.signo != 0;
    waiting_set = set;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(timeout_ns < 0 ? 0 : timeout_ns);
    bool got = false;
    for (;;) {
        if (pick()) { got = true; break; }
        if (proc.exiting) break;
        if (timeout_ns < 0) sig_cv.wait(lk);
        else if (sig_cv.wait_until(lk, deadline) == std::cv_status::timeout) { got = pick(); break; }
    }
    waiting_set = 0;
    return got;
}

s64 Process::timer_syscall(Thread& th, u32 nr, const u32* a) {
    if (!timers) timers = new Timers(*this);
    Timers& T = *timers;
    switch (nr) {
    case 257: {  // timer_create(clock, sevp, timerid)
        PTimer x;
        x.clock = int(a[0]);
        x.tid = th.tid;
        if (a[1]) {
            u32 sev[4];
            if (!mem.copy_in(sev, a[1], 16)) return -L_EFAULT;
            x.value = sev[0];
            x.signo = int(sev[1]);
            x.notify = int(sev[2]);
            if (x.notify & SIGEV_THREAD_ID_) x.tid = sev[3];
        }
        if (x.notify != SIGEV_NONE_ && (x.signo < 1 || x.signo > 64)) return -L_EINVAL;
        std::lock_guard lk(T.mu);
        const int id = T.next_id++;
        if (!a[1]) x.value = u32(id);
        if (!mem.put<s32>(a[2], id)) return -L_EFAULT;
        T.t[id] = x;
        return 0;
    }
    case 258: {  // timer_settime(id, flags, new, old)
        s32 nv[4];
        if (!mem.copy_in(nv, a[2], 16)) return -L_EFAULT;
        std::lock_guard lk(T.mu);
        auto it = T.t.find(int(a[0]));
        if (it == T.t.end()) return -L_EINVAL;
        PTimer& x = it->second;
        const u64 now = mono_ns();
        if (a[3]) {
            const u64 rem = x.armed && x.next > now ? x.next - now : 0;
            const s32 ov[4] = {s32(x.interval / 1000000000ULL), s32(x.interval % 1000000000ULL),
                               s32(rem / 1000000000ULL), s32(rem % 1000000000ULL)};
            if (!mem.copy_out(a[3], ov, 16)) return -L_EFAULT;
        }
        const u64 interval = u64(nv[0]) * 1000000000ULL + u64(nv[1]);
        const s64 value = s64(nv[2]) * 1000000000LL + nv[3];
        x.interval = interval;
        x.overrun = 0;
        if (value == 0) {
            x.armed = false;
        } else {
            u64 at;
            if (a[1] & 1) {  // TIMER_ABSTIME, in the timer's clock
                const s64 clk_now = (x.clock == 0 || x.clock == 5) ? s64(realtime_ns()) : s64(now);
                at = u64(std::max<s64>(0, value - clk_now)) + now;
            } else {
                at = now + u64(value);
            }
            x.next = at;
            x.armed = true;
        }
        SetEvent(T.ev);
        return 0;
    }
    case 259: {  // timer_gettime(id, cur)
        std::lock_guard lk(T.mu);
        auto it = T.t.find(int(a[0]));
        if (it == T.t.end()) return -L_EINVAL;
        const PTimer& x = it->second;
        const u64 now = mono_ns();
        const u64 rem = x.armed && x.next > now ? x.next - now : (x.armed ? 1 : 0);
        const s32 ov[4] = {s32(x.interval / 1000000000ULL), s32(x.interval % 1000000000ULL),
                           s32(rem / 1000000000ULL), s32(rem % 1000000000ULL)};
        return mem.copy_out(a[1], ov, 16) ? 0 : -L_EFAULT;
    }
    case 260: {  // timer_getoverrun
        std::lock_guard lk(T.mu);
        auto it = T.t.find(int(a[0]));
        return it == T.t.end() ? -L_EINVAL : s64(it->second.overrun);
    }
    case 261: {  // timer_delete
        std::lock_guard lk(T.mu);
        return T.t.erase(int(a[0])) ? 0 : -L_EINVAL;
    }
    }
    return -L_ENOSYS;
}
}  // namespace unspike
