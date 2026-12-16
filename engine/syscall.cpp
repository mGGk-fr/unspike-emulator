// syscall.cpp - Linux ARM EABI system calls translated to Win32.
#include <windows.h>

#include <algorithm>
#include <condition_variable>

#include "unspike.h"

namespace unspike {
enum : int { AT_FDCWD_ = -100, AT_SYMLINK_NOFOLLOW_ = 0x100, AT_REMOVEDIR_ = 0x200, AT_EMPTY_PATH_ = 0x1000 };
enum : int { O_CLOEXEC_ = 02000000, O_NONBLOCK_ = 04000 };

// ------------------------------------------------------------ console
void audio_note_stderr(const void* b, u32 n);  // audio.cpp

class ConsoleFile : public File {
public:
    explicit ConsoleFile(DWORD which) : h_(GetStdHandle(which)), is_err_(which == STD_ERROR_HANDLE) {}
    s64 read(void* b, u32 n) override {
        DWORD r = 0;
        if (!ReadFile(h_, b, n, &r, nullptr)) return 0;
        return r;
    }
    s64 write(const void* b, u32 n) override {
        DWORD w = 0;
        if (is_err_) audio_note_stderr(b, n);  // the game's volume (audio.cpp)
        if (!WriteFile(h_, b, n, &w, nullptr)) return -L_EIO;
        return w;
    }
    int fstat(Stat& st) override {
        st.mode = S_IFIFO_ | 0600;  // a pipe: the guest sees no tty, like a redirected run
        return 0;
    }
private:
    HANDLE h_;
    bool is_err_;
};

FilePtr make_console(DWORD which) {
    auto f = std::make_shared<ConsoleFile>(which);
    f->path = "/dev/console";
    return f;
}

// ------------------------------------------------------------ eventfd
class EventFd : public File {
public:
    EventFd(u64 init, bool nonblock) : v_(init), nonblock_(nonblock) {}
    s64 read(void* b, u32 n) override {
        if (n < 8) return -L_EINVAL;
        std::unique_lock lk(mu_);
        if (v_ == 0 && nonblock_) return -L_EAGAIN;
        cv_.wait(lk, [&] { return v_ != 0; });
        memcpy(b, &v_, 8);
        v_ = 0;
        return 8;
    }
    s64 write(const void* b, u32 n) override {
        if (n < 8) return -L_EINVAL;
        u64 add;
        memcpy(&add, b, 8);
        {
            std::lock_guard lk(mu_);
            v_ += add;
        }
        cv_.notify_all();
        return 8;
    }
    int fstat(Stat& st) override { st.mode = 0600; return 0; }
    bool readable() { std::lock_guard lk(mu_); return v_ != 0; }
    int poll_events() override { return (readable() ? 1 : 0) | 4; }
private:
    std::mutex mu_;
    std::condition_variable cv_;
    u64 v_;
    bool nonblock_;
};

// ------------------------------------------------------------ pipes
// pipe(2), pipe2(2) and socketpair(AF_UNIX) - GStreamer's wake-up channels
// (gst_poll_new's control socket pair, the plugin loader's pipes). A pipe is
// one byte queue; a socket pair is two, crossed. Reads block until data or
// until every writer is gone (then 0, end of file); writes to a queue nobody
// reads any more fail with EPIPE.
struct PipeBuf {
    static constexpr size_t CAP = 65536;
    std::mutex mu;
    std::condition_variable cv;
    std::deque<u8> data;
    bool reader = true, writer = true;  // an end still open
};

class PipeEnd : public File {
public:
    PipeEnd(std::shared_ptr<PipeBuf> rd, std::shared_ptr<PipeBuf> wr, bool sock)
        : rd_(std::move(rd)), wr_(std::move(wr)), sock_(sock) {}
    ~PipeEnd() override {
        if (rd_) { std::lock_guard lk(rd_->mu); rd_->reader = false; rd_->cv.notify_all(); }
        if (wr_) { std::lock_guard lk(wr_->mu); wr_->writer = false; wr_->cv.notify_all(); }
    }
    s64 read(void* b, u32 n) override {
        if (!rd_) return -L_EBADF;
        if (!n) return 0;
        std::unique_lock lk(rd_->mu);
        while (rd_->data.empty()) {
            if (!rd_->writer) return 0;
            if (flags & O_NONBLOCK_) return -L_EAGAIN;
            rd_->cv.wait_for(lk, std::chrono::milliseconds(100));
        }
        const u32 k = u32(std::min<size_t>(n, rd_->data.size()));
        std::copy_n(rd_->data.begin(), k, static_cast<u8*>(b));
        rd_->data.erase(rd_->data.begin(), rd_->data.begin() + k);
        rd_->cv.notify_all();
        return k;
    }
    s64 write(const void* b, u32 n) override {
        if (!wr_) return -L_EBADF;
        const u8* p = static_cast<const u8*>(b);
        u32 done = 0;
        std::unique_lock lk(wr_->mu);
        while (done < n) {
            if (!wr_->reader) return done ? s64(done) : -L_EPIPE;
            const size_t room = PipeBuf::CAP - wr_->data.size();
            if (!room) {
                if (flags & O_NONBLOCK_) return done ? s64(done) : -L_EAGAIN;
                wr_->cv.wait_for(lk, std::chrono::milliseconds(100));
                continue;
            }
            const u32 k = u32(std::min<size_t>(room, n - done));
            wr_->data.insert(wr_->data.end(), p + done, p + done + k);
            done += k;
            wr_->cv.notify_all();
        }
        return done;
    }
    int fstat(Stat& st) override {
        st.mode = (sock_ ? S_IFSOCK_ : S_IFIFO_) | 0600;
        return 0;
    }
    int poll_events() override {
        int ev = 0;
        if (rd_) {
            std::lock_guard lk(rd_->mu);
            if (!rd_->data.empty()) ev |= 1;
            if (!rd_->writer) ev |= 1 | 16;  // readable: end of file
        }
        if (wr_) {
            std::lock_guard lk(wr_->mu);
            if (!wr_->reader) ev |= 8;
            else if (wr_->data.size() < PipeBuf::CAP) ev |= 4;
        }
        return ev;
    }
private:
    std::shared_ptr<PipeBuf> rd_, wr_;
    bool sock_;
};

// ------------------------------------------------------------ fds
int Process::add_fd(FilePtr f, int minfd) {
    std::lock_guard lk(fd_mu);
    for (size_t i = size_t(minfd); i < 4096; i++) {
        if (i >= fds.size()) { fds.resize(i + 1); cloexec.resize(i + 1, false); }
        if (!fds[i]) { fds[i] = std::move(f); cloexec[i] = false; return int(i); }
    }
    return -L_EMFILE;
}

FilePtr Process::get_fd(int fd) {
    std::lock_guard lk(fd_mu);
    if (fd < 0 || size_t(fd) >= fds.size()) return nullptr;
    return fds[fd];
}

int Process::close_fd(int fd) {
    FilePtr dead;  // destroyed outside the lock
    std::lock_guard lk(fd_mu);
    if (fd < 0 || size_t(fd) >= fds.size() || !fds[fd]) return -L_EBADF;
    dead = std::move(fds[fd]);
    return 0;
}

std::string Process::abs_path(int dirfd, const std::string& p) {
    if (!p.empty() && p[0] == '/') return path_normalize(p);
    std::string base = cwd;
    if (dirfd != AT_FDCWD_) {
        FilePtr f = get_fd(dirfd);
        if (f) base = f->path;
    }
    return path_normalize(path_join(base, p));
}

// ------------------------------------------------------------ helpers
static void put_stat64(u8* o, const Stat& s) {
    memset(o, 0, 104);
    auto w32 = [&](int off, u32 v) { memcpy(o + off, &v, 4); };
    auto w64 = [&](int off, u64 v) { memcpy(o + off, &v, 8); };
    w64(0, s.dev);
    w32(12, u32(s.ino));
    w32(16, s.mode);
    w32(20, s.nlink);
    w32(24, s.uid);
    w32(28, s.gid);
    w64(32, s.rdev);
    w64(48, u64(s.size));
    w32(56, s.blksize);
    w64(64, s.blocks);
    w32(72, u32(s.atime));
    w32(80, u32(s.mtime));
    w32(88, u32(s.ctime));
    w64(96, s.ino);
}

static u64 clock_ns(int clk) {
    switch (clk) {
    case 0: case 5:  // REALTIME, REALTIME_COARSE
        return realtime_ns();
    case 2: {        // PROCESS_CPUTIME_ID
        FILETIME c, e, k, u;
        GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        return ((u64(k.dwHighDateTime) << 32 | k.dwLowDateTime) + (u64(u.dwHighDateTime) << 32 | u.dwLowDateTime)) * 100;
    }
    case 3: {        // THREAD_CPUTIME_ID
        FILETIME c, e, k, u;
        GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u);
        return ((u64(k.dwHighDateTime) << 32 | k.dwLowDateTime) + (u64(u.dwHighDateTime) << 32 | u.dwLowDateTime)) * 100;
    }
    default:         // MONOTONIC, MONOTONIC_RAW, MONOTONIC_COARSE, BOOTTIME
        return mono_ns();
    }
}

struct Futex {
    // WaitOnAddress based: spurious wake-ups are allowed by futex semantics,
    // so REQUEUE degrades to waking everyone.
    static int wait(u8* addr, u32 val, s64 timeout_ns) {
        const DWORD ms = timeout_ns < 0 ? INFINITE : DWORD(std::min<s64>((timeout_ns + 999999) / 1000000, 0x7ffffffe));
        if (*reinterpret_cast<volatile u32*>(addr) != val) return -L_EAGAIN;
        if (!WaitOnAddress(addr, &val, 4, ms)) return GetLastError() == ERROR_TIMEOUT ? -L_ETIMEDOUT : 0;
        return 0;
    }
    static void wake(u8* addr, u32 n) {
        if (n == 0) return;
        if (n == 1) WakeByAddressSingle(addr);
        else WakeByAddressAll(addr);
    }
};

static int futex_op(Process& p, u32 uaddr, int op, u32 val, u32 timeout, u32 uaddr2, u32 val3) {
    const int cmd = op & 127;
    const bool realtime = op & 256;
    if (!p.mem.check(uaddr, 4, P_R)) return -L_EFAULT;
    u8* a = p.mem.ptr(uaddr);
    switch (cmd) {
    case 0:    // WAIT (relative timeout)
    case 9: {  // WAIT_BITSET (absolute timeout)
        s64 ns = -1;
        if (timeout) {
            s32 ts[2];
            if (!p.mem.get(timeout, ts)) return -L_EFAULT;
            ns = s64(ts[0]) * 1000000000 + ts[1];
            if (cmd == 9) ns -= s64(realtime ? realtime_ns() : mono_ns());
            if (ns < 0) ns = 0;
        }
        return Futex::wait(a, val, ns);
    }
    case 1: case 10:  // WAKE, WAKE_BITSET
        Futex::wake(a, val);
        return 0;
    case 3: case 4:   // REQUEUE, CMP_REQUEUE
        if (cmd == 4 && *reinterpret_cast<volatile u32*>(a) != val3) return -L_EAGAIN;
        WakeByAddressAll(a);
        return 0;
    case 5: {         // WAKE_OP
        if (!p.mem.check(uaddr2, 4, P_W)) return -L_EFAULT;
        volatile LONG* a2 = reinterpret_cast<volatile LONG*>(p.mem.ptr(uaddr2));
        const int wop = (val3 >> 28) & 7, cmp = (val3 >> 24) & 15;
        s32 oparg = s32(val3 << 8) >> 20, cmparg = s32(val3 << 20) >> 20;
        if ((val3 >> 28) & 8) oparg = 1 << (oparg & 31);
        LONG old, nv;
        do {
            old = *a2;
            switch (wop) {
            case 0: nv = oparg; break;
            case 1: nv = old + oparg; break;
            case 2: nv = old | oparg; break;
            case 3: nv = old & ~oparg; break;
            case 4: nv = old ^ oparg; break;
            default: return -L_ENOSYS;
            }
        } while (InterlockedCompareExchange(a2, nv, old) != old);
        Futex::wake(a, val);
        bool c = false;
        switch (cmp) {
        case 0: c = old == cmparg; break;
        case 1: c = old != cmparg; break;
        case 2: c = old < cmparg; break;
        case 3: c = old <= cmparg; break;
        case 4: c = old > cmparg; break;
        case 5: c = old >= cmparg; break;
        }
        if (c) Futex::wake(p.mem.ptr(uaddr2), timeout /* val2 */);
        return 0;
    }
    default:
        if (g_verbose) logf("[unspike] futex op %d not supported\n", op);
        return -L_ENOSYS;
    }
}

static const char* syscall_name(u32 nr) {
    switch (nr) {
#define N(n, s) case n: return #s;
    N(1, exit) N(3, read) N(4, write) N(5, open) N(6, close) N(10, unlink) N(11, execve) N(12, chdir)
    N(15, chmod) N(19, lseek) N(20, getpid) N(33, access) N(36, sync) N(37, kill) N(38, rename) N(39, mkdir)
    N(40, rmdir) N(41, dup) N(42, pipe) N(43, times) N(45, brk) N(54, ioctl) N(60, umask) N(63, dup2)
    N(64, getppid) N(77, getrusage) N(78, gettimeofday) N(85, readlink) N(91, munmap) N(93, ftruncate)
    N(99, statfs) N(114, wait4) N(116, sysinfo) N(118, fsync) N(120, clone) N(122, uname) N(125, mprotect)
    N(140, _llseek) N(141, getdents) N(142, _newselect) N(146, writev) N(148, fdatasync) N(158, sched_yield)
    N(159, sched_get_priority_max) N(160, sched_get_priority_min) N(162, nanosleep) N(163, mremap) N(168, poll)
    N(172, prctl) N(173, rt_sigreturn) N(174, rt_sigaction) N(175, rt_sigprocmask) N(177, rt_sigtimedwait)
    N(180, pread64) N(181, pwrite64) N(183, getcwd) N(186, sigaltstack) N(191, ugetrlimit) N(192, mmap2)
    N(194, ftruncate64) N(195, stat64) N(196, lstat64) N(197, fstat64) N(199, getuid32) N(200, getgid32)
    N(201, geteuid32) N(202, getegid32) N(217, getdents64) N(220, madvise) N(221, fcntl64) N(224, gettid)
    N(240, futex) N(242, sched_getaffinity) N(248, exit_group) N(256, set_tid_address) N(257, timer_create)
    N(258, timer_settime) N(259, timer_gettime) N(260, timer_getoverrun) N(261, timer_delete) N(263, clock_gettime)
    N(264, clock_getres) N(265, clock_nanosleep) N(266, statfs64) N(267, fstatfs64) N(268, tgkill)
    N(281, socket) N(322, openat) N(327, fstatat64) N(328, unlinkat) N(334, faccessat) N(338, set_robust_list)
    N(356, eventfd2) N(369, prlimit64) N(0xf0002, cacheflush) N(0xf0005, set_tls)
#undef N
    default: return nullptr;
    }
}

// ------------------------------------------------------------ dispatch
s64 Process::syscall(Thread& t) {
    u32* r = t.regs();
    const u32 nr = r[7];
    const u32 a0 = r[0], a1 = r[1], a2 = r[2], a3 = r[3], a4 = r[4], a5 = r[5];
    s64 ret = -L_ENOSYS;
    std::string s1, s2;
    auto path_arg = [&](u32 g, std::string& out) -> bool { return mem.read_cstr(g, out); };
    auto wbuf = [&](u32 g, u32 n) -> u8* { return mem.check(g, n, P_W) ? mem.ptr(g) : nullptr; };
    auto rbuf = [&](u32 g, u32 n) -> const u8* { return mem.check(g, n, P_R) ? mem.ptr(g) : nullptr; };
    auto do_stat = [&](int dirfd, u32 pathp, u32 statp, bool follow, bool empty_ok) -> s64 {
        Stat st;
        int rr;
        if (!path_arg(pathp, s1)) return -L_EFAULT;
        if (s1.empty() && empty_ok) {
            FilePtr f = get_fd(dirfd);
            if (!f) return -L_EBADF;
            rr = f->fstat(st);
        } else {
            if (s1.empty()) return -L_ENOENT;
            rr = vfs.stat(abs_path(dirfd, s1), st, follow);
        }
        if (rr < 0) return rr;
        u8* o = wbuf(statp, 104);
        if (!o) return -L_EFAULT;
        put_stat64(o, st);
        return 0;
    };
    auto do_open = [&](int dirfd, u32 pathp, int flags, u32 mode) -> s64 {
        if (!path_arg(pathp, s1)) return -L_EFAULT;
        FilePtr f;
        int rr = vfs.open(abs_path(dirfd, s1), flags, mode, f);
        if (rr < 0) return rr;
        f->flags = flags;
        const int fd = add_fd(f);
        if (fd >= 0 && (flags & O_CLOEXEC_)) { std::lock_guard lk(fd_mu); cloexec[fd] = true; }
        return fd;
    };
    auto do_readlink = [&](int dirfd, u32 pathp, u32 buf, u32 size) -> s64 {
        if (!path_arg(pathp, s1)) return -L_EFAULT;
        std::string out;
        int rr = vfs.readlink(abs_path(dirfd, s1), out);
        if (rr < 0) return rr;
        const u32 n = std::min<u32>(size, u32(out.size()));
        if (!mem.copy_out(buf, out.data(), n)) return -L_EFAULT;
        return n;
    };
    auto sleep_ts = [&](u32 tsp) -> s64 {
        s32 ts[2];
        if (!mem.get(tsp, ts)) return -L_EFAULT;
        if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000) return -L_EINVAL;
        sleep_ns(u64(ts[0]) * 1000000000ULL + u64(ts[1]));
        return 0;
    };

    switch (nr) {
    // ---- process / threads
    case 1: {  // exit (this thread)
        if (t.clear_child_tid && mem.check(t.clear_child_tid, 4, P_W)) {
            mem.put<u32>(t.clear_child_tid, 0);
            WakeByAddressAll(mem.ptr(t.clear_child_tid));
        }
        exit_code = int(a0 & 0xff);
        t.exited = true;
        t.halt();
        ret = NORET;
        break;
    }
    case 248:  // exit_group
        exit_code = int(a0 & 0xff);
        exiting = true;
        fflush(stdout);
        ExitProcess(UINT(a0 & 0xff));
    case 120: {  // clone(flags, stack, ptid, tls, ctid)
        enum : u32 { CLONE_VM = 0x100, CLONE_THREAD = 0x10000, CLONE_SETTLS = 0x80000, CLONE_PARENT_SETTID = 0x100000,
                     CLONE_CHILD_CLEARTID = 0x200000, CLONE_CHILD_SETTID = 0x01000000 };
        if (!(a0 & CLONE_VM) || !(a0 & CLONE_THREAD)) {
            if (g_verbose) logf("[unspike] fork-style clone(%#x) not supported\n", a0);
            ret = -L_EAGAIN;
            break;
        }
        Thread* c = new_thread();
        u32* cr = c->regs();
        memcpy(cr, r, 16 * 4);
        memcpy(c->ext_regs(), t.ext_regs(), 64 * 4);
        c->set_cpsr(t.cpsr());
        c->set_fpscr(t.fpscr());
        cr[0] = 0;
        if (a1) cr[13] = a1;
        c->tls = (a0 & CLONE_SETTLS) ? a3 : t.tls;
        c->tls_rw = t.tls_rw;
        c->sigmask = t.sigmask;
        if (a0 & CLONE_PARENT_SETTID) mem.put<u32>(a2, c->tid);
        if (a0 & CLONE_CHILD_SETTID) mem.put<u32>(a4, c->tid);
        if (a0 & CLONE_CHILD_CLEARTID) c->clear_child_tid = a4;
        ret = c->tid;
        c->start_host_thread();
        break;
    }
    case 20: ret = pid; break;                      // getpid
    case 224: ret = t.tid; break;                   // gettid
    case 64: ret = 1; break;                        // getppid
    case 199: case 200: case 201: case 202: ret = 0; break;  // get[e]uid32 / get[e]gid32
    case 205: ret = 0; break;                       // getgroups32
    case 256: t.clear_child_tid = a0; ret = t.tid; break;  // set_tid_address
    case 338: t.robust_list = a0; ret = 0; break;   // set_robust_list
    case 172: {  // prctl: the thread's name (PR_SET_NAME / PR_GET_NAME, 16 bytes with the NUL); the rest succeeds
        ret = 0;
        if (a0 == 15) {
            char nm[17] = {};
            for (u32 k = 0; k < 16 && mem.check(a1 + k, 1, P_R) && (nm[k] = char(*mem.ptr(a1 + k))); k++) {}
            set_thread_name(t.tid, nm);
        } else if (a0 == 16) {
            const std::string nm = thread_name(t.tid).substr(0, 15);
            if (!mem.copy_out(a1, nm.c_str(), u32(nm.size() + 1))) ret = -L_EFAULT;
        }
        break;
    }
    case 60: ret = 022; break;                      // umask
    case 114: ret = -L_ECHILD; break;               // wait4
    case 11: ret = -L_ENOSYS; break;                // execve (fork is not supported either)
    case 0xf0005: t.tls = a0; ret = 0; break;       // ARM set_tls
    case 0xf0002: invalidate_code(a0, a1 - a0); ret = 0; break;  // ARM cacheflush
    case 0xf0001: ret = 0; break;                   // ARM breakpoint

    // ---- signals (recorded; only synchronous delivery is planned)
    case 174: {  // rt_sigaction(sig, act, oact, size)
        if (a0 < 1 || a0 > 64) { ret = -L_EINVAL; break; }
        std::lock_guard lk(sig_mu);
        SigAction& sa = sigactions[a0];
        if (a2) {
            u32 o[5] = {sa.handler, sa.flags, sa.restorer, u32(sa.mask), u32(sa.mask >> 32)};
            if (!mem.copy_out(a2, o, 20)) { ret = -L_EFAULT; break; }
        }
        if (a1) {
            u32 n[5];
            if (!mem.copy_in(n, a1, 20)) { ret = -L_EFAULT; break; }
            sa = {n[0], n[1], n[2], u64(n[3]) | (u64(n[4]) << 32)};
        }
        ret = 0;
        break;
    }
    case 175: {  // rt_sigprocmask(how, set, oset, size)
        if (a2 && !mem.put<u64>(a2, t.sigmask)) { ret = -L_EFAULT; break; }
        if (a1) {
            u64 s;
            if (!mem.get(a1, s)) { ret = -L_EFAULT; break; }
            if (a0 == 0) t.sigmask |= s;
            else if (a0 == 1) t.sigmask &= ~s;
            else if (a0 == 2) t.sigmask = s;
            else { ret = -L_EINVAL; break; }
        }
        ret = 0;
        break;
    }
    case 177: {  // rt_sigtimedwait(set, info, timeout, size)
        u64 set;
        if (!mem.get(a0, set)) { ret = -L_EFAULT; break; }
        s64 ns = -1;
        if (a2) {
            s32 ts[2];
            if (!mem.get(a2, ts)) { ret = -L_EFAULT; break; }
            ns = s64(ts[0]) * 1000000000LL + ts[1];
        }
        SigInfo si;
        if (!t.wait_signal(set, ns, si)) { ret = -L_EAGAIN; break; }
        if (a1) {
            u8 info[128] = {};
            const s32 f[5] = {si.signo, 0, si.code, si.a, si.b};
            memcpy(info, f, sizeof f);
            memcpy(info + 20, &si.value, 4);
            if (!mem.copy_out(a1, info, sizeof info)) { ret = -L_EFAULT; break; }
        }
        ret = si.signo;
        break;
    }
    case 186: ret = 0; break;  // sigaltstack
    case 37: case 238: case 268: {  // kill(pid, sig), tkill(tid, sig), tgkill(pid, tid, sig)
        const u32 sig = nr == 268 ? a2 : a1;
        const u32 target = nr == 37 ? (a0 == pid ? 0 : a0) : (nr == 268 ? a1 : a0);
        if (sig == 0) { ret = 0; break; }
        if (sig > 64) { ret = -L_EINVAL; break; }
        SigInfo si;
        si.signo = int(sig);
        si.code = nr == 37 ? 0 : -6;  // SI_USER / SI_TKILL
        si.a = s32(pid);
        ret = post_signal(target, si) ? 0 : -L_ESRCH;
        break;
    }
    case 257: case 258: case 259: case 260: case 261: {  // timer_create .. timer_delete
        const u32 args[6] = {a0, a1, a2, a3, a4, a5};
        ret = timer_syscall(t, nr, args);
        break;
    }

    // ---- memory
    case 45: ret = mem.brk(a0); break;  // brk
    case 192: {  // mmap2(addr, len, prot, flags, fd, pgoff)
        enum : u32 { MAP_SHARED = 1, MAP_FIXED = 0x10, MAP_ANON = 0x20 };
        const int prot = int(a2 & 7);
        if (a3 & MAP_ANON) {
            ret = mem.map(a0, a1, prot, a3 & MAP_FIXED);
            break;
        }
        FilePtr f = get_fd(int(a4));
        if (!f) { ret = -L_EBADF; break; }
        // a host file shared with others: a real file view, coherent both ways
        if ((a3 & MAP_SHARED) && !(a3 & MAP_FIXED) && f->host_handle()) {
            const s64 v = mem.map_shared(a1, prot, f->host_handle(), u64(a5) * 4096);
            if (v != -L_ENODEV) {
                if (g_verbose && v >= 0) logf("[unspike] MAP_SHARED %s -> file view at %08x+%x\n", f->path.c_str(), u32(v), a1);
                ret = v;
                break;
            }
        }
        // a big read-only mapping of a file of the card (an asset archive):
        // views of the card image, no copy (UNSPIKE_NO_VIEWS=1: copied whole)
        static const bool no_views = getenv("UNSPIKE_NO_VIEWS") != nullptr;
        if (prot == P_R && !(a3 & MAP_FIXED) && a1 >= (1u << 20) && !no_views) {
            const u64 off = u64(a5) * 4096;
            u32 viewed = 0;
            const s64 v = mem.map_image(a1, *f, off, viewed);
            if (v >= 0) {
                if (viewed < a1) {  // the rest, private: the end of the file, an extent out of step
                    const s64 n = f->pread(mem.ptr(u32(v) + viewed), a1 - viewed, s64(off + viewed));
                    if (n < 0) { mem.unmap(u32(v), a1); ret = n; break; }
                    mem.protect(u32(v) + viewed, a1 - viewed, prot);
                }
                if (g_verbose) logf("[unspike] %s: %u KiB as views of the card image at %08x, %u KiB copied\n", f->path.c_str(),
                                    viewed >> 10, u32(v), (a1 - std::min(a1, viewed)) >> 10);
                ret = v;
                break;
            }
        }
        s64 at = mem.map(a0, a1, P_R | P_W, a3 & MAP_FIXED);
        if (at < 0) { ret = at; break; }
        s64 n = f->pread(mem.ptr(u32(at)), a1, s64(a5) * 4096);
        if (n < 0) { mem.unmap(u32(at), a1); ret = n; break; }
        if (prot != (P_R | P_W)) mem.protect(u32(at), a1, prot);
        if ((a3 & MAP_SHARED) && (prot & P_W) && g_verbose)
            logf("[unspike] MAP_SHARED writable mapping of %s (not coherent)\n", f->path.c_str());
        ret = at;
        break;
    }
    case 91: ret = mem.unmap(a0, a1); break;               // munmap
    case 125: ret = mem.protect(a0, a1, int(a2 & 7)); break;  // mprotect
    case 220:  // madvise
        if (a2 == 4) mem.zero(a0, a1);  // MADV_DONTNEED
        ret = 0;
        break;
    case 163: {  // mremap(old, oldlen, newlen, flags, new)
        if (mem.shared(a0)) { ret = -L_ENOMEM; break; }  // file views do not move or grow
        const u32 ol = (a1 + PAGE - 1) & ~(PAGE - 1), nl = (a2 + PAGE - 1) & ~(PAGE - 1);
        if (nl <= ol) { if (nl < ol) mem.unmap(a0 + nl, ol - nl); ret = a0; break; }
        s64 grow = mem.map(a0 + ol, nl - ol, mem.page_prot(a0), false);
        if (grow == s64(a0 + ol)) { ret = a0; break; }
        if (grow >= 0) mem.unmap(u32(grow), nl - ol);
        if (!(a3 & 1)) { ret = -L_ENOMEM; break; }
        s64 at = mem.map(0, nl, P_R | P_W, false);
        if (at < 0) { ret = at; break; }
        memcpy(mem.ptr(u32(at)), mem.ptr(a0), ol);
        mem.protect(u32(at), nl, mem.page_prot(a0));
        mem.unmap(a0, ol);
        ret = at;
        break;
    }
    case 150: case 151: case 152: case 153: ret = 0; break;  // mlock family

    // ---- files
    case 3: {  // read
        FilePtr f = get_fd(int(a0));
        if (!f) { ret = -L_EBADF; break; }
        u8* b = wbuf(a1, a2);
        ret = b ? f->read(b, a2) : -L_EFAULT;
        break;
    }
    case 4: {  // write
        FilePtr f = get_fd(int(a0));
        if (!f) { ret = -L_EBADF; break; }
        const u8* b = rbuf(a1, a2);
        ret = b ? f->write(b, a2) : -L_EFAULT;
        break;
    }
    case 145: case 146: {  // readv / writev
        FilePtr f = get_fd(int(a0));
        if (!f) { ret = -L_EBADF; break; }
        s64 total = 0;
        for (u32 i = 0; i < a2; i++) {
            u32 iov[2];
            if (!mem.get(a1 + i * 8, iov)) { total = -L_EFAULT; break; }
            if (!iov[1]) continue;
            s64 n;
            if (nr == 146) { const u8* b = rbuf(iov[0], iov[1]); n = b ? f->write(b, iov[1]) : -L_EFAULT; }
            else { u8* b = wbuf(iov[0], iov[1]); n = b ? f->read(b, iov[1]) : -L_EFAULT; }
            if (n < 0) { if (total == 0) total = n; break; }
            total += n;
            if (u32(n) < iov[1]) break;
        }
        ret = total;
        break;
    }
    case 180: case 181: {  // pread64 / pwrite64(fd, buf, n, pad, lo, hi)
        FilePtr f = get_fd(int(a0));
        if (!f) { ret = -L_EBADF; break; }
        const s64 off = s64(u64(a4) | (u64(a5) << 32));
        if (nr == 180) { u8* b = wbuf(a1, a2); ret = b ? f->pread(b, a2, off) : -L_EFAULT; }
        else { const u8* b = rbuf(a1, a2); ret = b ? f->pwrite(b, a2, off) : -L_EFAULT; }
        break;
    }
    case 5: ret = do_open(AT_FDCWD_, a0, int(a1), a2); break;     // open
    case 322: ret = do_open(int(a0), a1, int(a2), a3); break;     // openat
    case 6: ret = close_fd(int(a0)); break;                       // close
    case 19: {  // lseek
        FilePtr f = get_fd(int(a0));
        ret = f ? f->lseek(s32(a1), int(a2)) : -L_EBADF;
        break;
    }
    case 140: {  // _llseek(fd, hi, lo, result, whence)
        FilePtr f = get_fd(int(a0));
        if (!f) { ret = -L_EBADF; break; }
        s64 n = f->lseek(s64((u64(a1) << 32) | a2), int(a4));
        if (n >= 0 && !mem.put<s64>(a3, n)) n = -L_EFAULT;
        ret = n < 0 ? n : 0;
        break;
    }
    case 197: {  // fstat64
        FilePtr f = get_fd(int(a0));
        if (!f) { ret = -L_EBADF; break; }
        Stat st;
        int rr = f->fstat(st);
        u8* o = wbuf(a1, 104);
        if (rr < 0) ret = rr;
        else if (!o) ret = -L_EFAULT;
        else { put_stat64(o, st); ret = 0; }
        break;
    }
    case 195: ret = do_stat(AT_FDCWD_, a0, a1, true, false); break;   // stat64
    case 196: ret = do_stat(AT_FDCWD_, a0, a1, false, false); break;  // lstat64
    case 327: ret = do_stat(int(a0), a1, a2, !(a3 & AT_SYMLINK_NOFOLLOW_), a3 & AT_EMPTY_PATH_); break;  // fstatat64
    case 33: case 334: {  // access / faccessat
        const int dirfd = nr == 33 ? AT_FDCWD_ : int(a0);
        if (!path_arg(nr == 33 ? a0 : a1, s1)) { ret = -L_EFAULT; break; }
        Stat st;
        ret = vfs.stat(abs_path(dirfd, s1), st, true);
        break;
    }
    case 85: ret = do_readlink(AT_FDCWD_, a0, a1, a2); break;   // readlink
    case 332: ret = do_readlink(int(a0), a1, a2, a3); break;    // readlinkat
    case 217: case 141: {  // getdents64 / getdents
        FilePtr f = get_fd(int(a0));
        if (!f) { ret = -L_EBADF; break; }
        u8* b = wbuf(a1, a2);
        if (!b) { ret = -L_EFAULT; break; }
        if (nr == 217) { ret = f->getdents64(b, a2); break; }
        std::vector<u8> tmp(a2);
        s64 n = f->getdents64(tmp.data(), a2);
        if (n <= 0) { ret = n; break; }
        u32 in = 0, out = 0;
        while (in < u32(n)) {
            u16 rl64;
            memcpy(&rl64, &tmp[in + 16], 2);
            const char* name = reinterpret_cast<const char*>(&tmp[in + 19]);
            const u32 len = u32(strlen(name));
            const u32 rl = (10 + len + 2 + 3) & ~3u;
            u8* o = b + out;
            memset(o, 0, rl);
            const u32 ino = u32(tmp[in]) | (u32(tmp[in + 1]) << 8) | (u32(tmp[in + 2]) << 16) | (u32(tmp[in + 3]) << 24);
            const u32 off = u32(tmp[in + 8]) | (u32(tmp[in + 9]) << 8);
            memcpy(o, &ino, 4);
            memcpy(o + 4, &off, 4);
            const u16 rl16 = u16(rl);
            memcpy(o + 8, &rl16, 2);
            memcpy(o + 10, name, len);
            o[rl - 1] = tmp[in + 18];
            out += rl;
            in += rl64;
        }
        ret = out;
        break;
    }
    case 183: {  // getcwd
        if (a1 < cwd.size() + 1) { ret = -L_ERANGE; break; }
        ret = mem.copy_out(a0, cwd.c_str(), u32(cwd.size() + 1)) ? s64(cwd.size() + 1) : -L_EFAULT;
        break;
    }
    case 12: {  // chdir
        if (!path_arg(a0, s1)) { ret = -L_EFAULT; break; }
        std::string canon;
        int rr = vfs.resolve(abs_path(AT_FDCWD_, s1), canon, true);
        Stat st;
        if (rr >= 0) rr = vfs.stat(canon, st, true);
        if (rr >= 0 && (st.mode & S_IFMT_) != S_IFDIR_) rr = -L_ENOTDIR;
        if (rr >= 0) cwd = canon;
        ret = rr;
        break;
    }
    case 133: {  // fchdir
        FilePtr f = get_fd(int(a0));
        if (!f) { ret = -L_EBADF; break; }
        cwd = f->path;
        ret = 0;
        break;
    }
    case 39: case 323: {  // mkdir / mkdirat
        if (!path_arg(nr == 39 ? a0 : a1, s1)) { ret = -L_EFAULT; break; }
        ret = vfs.mkdir(abs_path(nr == 39 ? AT_FDCWD_ : int(a0), s1), nr == 39 ? a1 : a2);
        break;
    }
    case 10: case 40: case 328: {  // unlink / rmdir / unlinkat
        if (!path_arg(nr == 328 ? a1 : a0, s1)) { ret = -L_EFAULT; break; }
        const bool dir = nr == 40 || (nr == 328 && (a2 & AT_REMOVEDIR_));
        ret = vfs.unlink(abs_path(nr == 328 ? int(a0) : AT_FDCWD_, s1), dir);
        break;
    }
    case 38: case 329: {  // rename / renameat
        const bool at = nr == 329;
        if (!path_arg(at ? a1 : a0, s1) || !path_arg(at ? a3 : a1, s2)) { ret = -L_EFAULT; break; }
        ret = vfs.rename(abs_path(at ? int(a0) : AT_FDCWD_, s1), abs_path(at ? int(a2) : AT_FDCWD_, s2));
        break;
    }
    case 41: {  // dup
        FilePtr f = get_fd(int(a0));
        ret = f ? add_fd(f) : -L_EBADF;
        break;
    }
    case 63: case 358: {  // dup2 / dup3
        FilePtr f = get_fd(int(a0));
        if (!f) { ret = -L_EBADF; break; }
        if (a0 == a1) { ret = nr == 358 ? -L_EINVAL : a1; break; }
        if (a1 >= 4096) { ret = -L_EBADF; break; }
        FilePtr dead;
        {
            std::lock_guard lk(fd_mu);
            if (a1 >= fds.size()) { fds.resize(a1 + 1); cloexec.resize(a1 + 1, false); }
            dead = std::move(fds[a1]);
            fds[a1] = f;
            cloexec[a1] = nr == 358 && (a2 & O_CLOEXEC_);
        }
        ret = a1;
        break;
    }
    case 221: case 55: {  // fcntl64 / fcntl
        FilePtr f = get_fd(int(a0));
        if (!f) { ret = -L_EBADF; break; }
        switch (a1) {
        case 0: case 1030: {  // F_DUPFD, F_DUPFD_CLOEXEC
            int fd = add_fd(f, int(a2));
            if (fd >= 0 && a1 == 1030) { std::lock_guard lk(fd_mu); cloexec[fd] = true; }
            ret = fd;
            break;
        }
        case 1: { std::lock_guard lk(fd_mu); ret = cloexec[a0] ? 1 : 0; break; }
        case 2: { std::lock_guard lk(fd_mu); cloexec[a0] = a2 & 1; ret = 0; break; }
        case 3: ret = f->flags; break;
        case 4: f->flags = (f->flags & ~O_NONBLOCK_) | int(a2 & O_NONBLOCK_); ret = 0; break;
        case 5: case 6: case 7: case 12: case 13: case 14: ret = 0; break;  // record locks: single process
        default: ret = -L_EINVAL; break;
        }
        break;
    }
    case 54: {  // ioctl
        FilePtr f = get_fd(int(a0));
        ret = f ? f->ioctl(*this, a1, a2) : -L_EBADF;
        break;
    }
    case 93: case 194: {  // ftruncate / ftruncate64(fd, pad, lo, hi)
        FilePtr f = get_fd(int(a0));
        if (!f) { ret = -L_EBADF; break; }
        ret = f->truncate(nr == 93 ? s64(a1) : s64(u64(a2) | (u64(a3) << 32)));
        break;
    }
    case 36: case 373: ret = 0; break;                   // sync / syncfs
    case 118: case 148: {                                // fsync / fdatasync: the game's saves reach the disk
        FilePtr f = get_fd(int(a0));
        ret = f ? f->sync() : -L_EBADF;
        break;
    }
    case 15: case 94: case 182: case 198: case 212: case 306: case 325: case 333: case 348: ret = 0; break;  // chmod/chown/utimensat
    case 99: case 266: case 267: case 100: {  // statfs / statfs64 / fstatfs64 / fstatfs
        const u32 out = (nr == 266 || nr == 267) ? a2 : a1;
        u32 v[21] = {};
        v[0] = 0xEF53; v[1] = 4096;  // ext4, bsize
        if (nr == 99 || nr == 100) {
            v[2] = 1 << 20; v[3] = 1 << 19; v[4] = 1 << 19; v[5] = 1 << 18; v[6] = 1 << 17; v[9] = 255; v[10] = 4096;
            ret = mem.copy_out(out, v, 64) ? 0 : -L_EFAULT;
        } else {
            v[2] = 1 << 20; v[4] = 1 << 19; v[6] = 1 << 19; v[8] = 1 << 18; v[10] = 1 << 17; v[14] = 255; v[15] = 4096;
            ret = mem.copy_out(out, v, 84) ? 0 : -L_EFAULT;
        }
        break;
    }
    case 356: case 351: {  // eventfd2 / eventfd
        auto f = std::make_shared<EventFd>(a0, nr == 356 && (a1 & O_NONBLOCK_));
        f->path = "anon_inode:[eventfd]";
        ret = add_fd(f);
        break;
    }
    case 168: {  // poll(fds, n, timeout): files are ready, eventfds when non-zero
        const u64 deadline = s32(a2) < 0 ? ~0ULL : mono_ns() + u64(s32(a2)) * 1000000ULL;
        int ready;
        for (;;) {
            ready = 0;
            for (u32 i = 0; i < a1; i++) {
                u8 pf[8];
                if (!mem.copy_in(pf, a0 + i * 8, 8)) { ready = -L_EFAULT; break; }
                s32 fd;
                u16 ev;
                memcpy(&fd, pf, 4);
                memcpy(&ev, pf + 4, 2);
                u16 rev = 0;
                if (fd < 0) {
                } else if (FilePtr f = get_fd(fd)) {
                    const int pe = f->poll_events();  // POLLERR / POLLHUP even unasked
                    rev = u16((ev & pe) | (pe & (8 | 16)));
                } else {
                    rev = 0x20;  // POLLNVAL
                }
                mem.copy_out(a0 + i * 8 + 6, &rev, 2);
                if (rev) ready++;
            }
            if (ready != 0 || mono_ns() >= deadline || exiting) break;
            sleep_ns(std::min<u64>(1000000ULL, deadline - mono_ns()));
        }
        ret = ready;
        break;
    }
    case 142: {  // _newselect(n, r, w, e, timeout): used as a sleep
        if (a4) {
            s32 tv[2];
            if (!mem.get(a4, tv)) { ret = -L_EFAULT; break; }
            sleep_ns(u64(tv[0]) * 1000000000ULL + u64(tv[1]) * 1000ULL);
        }
        if (a0 && g_verbose) logf("[unspike] select() on %u fds treated as a sleep\n", a0);
        for (u32 set : {a1, a2, a3})
            if (set) { std::vector<u8> z((a0 + 7) / 8, 0); mem.copy_out(set, z.data(), u32(z.size())); }
        ret = 0;
        break;
    }
    case 42:     // pipe(fds[2])
    case 359:    // pipe2(fds[2], flags)
    case 288: {  // socketpair(domain, type, protocol, fds[2])
        const bool sock = nr == 288;
        if (sock && a0 != 1) { ret = -L_EAFNOSUPPORT; break; }  // AF_UNIX only
        const u32 out = sock ? a3 : a0;
        const u32 fl = sock ? (a1 & (O_NONBLOCK_ | O_CLOEXEC_)) : nr == 359 ? a1 : 0;
        if (sock && (a1 & 0xf) != 1 && (a1 & 0xf) != 5) { ret = -L_EINVAL; break; }  // STREAM / SEQPACKET
        auto b0 = std::make_shared<PipeBuf>();
        FilePtr e0, e1;
        if (sock) {
            auto b1 = std::make_shared<PipeBuf>();
            e0 = std::make_shared<PipeEnd>(b0, b1, true);
            e1 = std::make_shared<PipeEnd>(b1, b0, true);
        } else {
            e0 = std::make_shared<PipeEnd>(b0, nullptr, false);  // read end
            e1 = std::make_shared<PipeEnd>(nullptr, b0, false);  // write end
        }
        e0->flags = int(fl & O_NONBLOCK_) | (sock ? 2 : 0);
        e1->flags = int(fl & O_NONBLOCK_) | (sock ? 2 : 1);
        const s32 fd2[2] = {add_fd(e0), add_fd(e1)};
        if (fd2[0] < 0 || fd2[1] < 0) {
            std::lock_guard lk(fd_mu);
            for (s32 fd : fd2) if (fd >= 0) fds[fd].reset();
            ret = -L_EMFILE;
            break;
        }
        if (fl & O_CLOEXEC_) {
            std::lock_guard lk(fd_mu);
            cloexec[fd2[0]] = cloexec[fd2[1]] = true;
        }
        if (!mem.put(out, fd2)) {
            std::lock_guard lk(fd_mu);
            fds[fd2[0]].reset();
            fds[fd2[1]].reset();
            ret = -L_EFAULT;
            break;
        }
        ret = 0;
        break;
    }
    case 289:    // send(fd, buf, len, flags)
    case 290:    // sendto(fd, buf, len, flags, addr, alen): connected socket, address ignored
    case 291:    // recv(fd, buf, len, flags)
    case 292: {  // recvfrom(fd, buf, len, flags, addr, alen)
        FilePtr f = get_fd(a0);
        if (!f) { ret = -L_EBADF; break; }
        if (!dynamic_cast<PipeEnd*>(f.get())) { ret = -L_ENOTSOCK; break; }
        std::vector<u8> buf(std::min<u32>(a2, 1u << 20));
        const bool dontwait = a3 & 0x40;  // MSG_DONTWAIT
        const int saved = f->flags;
        if (dontwait) f->flags |= O_NONBLOCK_;
        if (nr <= 290) {
            if (!mem.copy_in(buf.data(), a1, u32(buf.size()))) ret = -L_EFAULT;
            else ret = f->write(buf.data(), u32(buf.size()));
        } else {
            const s64 n = f->read(buf.data(), u32(buf.size()));
            if (n > 0 && !mem.copy_out(a1, buf.data(), u32(n))) ret = -L_EFAULT;
            else ret = n;
            if (nr == 292 && n >= 0 && a5) { const u32 z = 0; mem.put(a5, z); }  // no address
        }
        if (dontwait) f->flags = saved;
        break;
    }
    case 281:  // socket
        if (g_verbose) logf("[unspike] socket(%u, %u, %u) not supported yet\n", a0, a1, a2);
        ret = -L_EAFNOSUPPORT;
        break;

    // ---- time
    case 263: {  // clock_gettime
        const u64 ns = clock_ns(int(a0));
        const s32 ts[2] = {s32(ns / 1000000000ULL), s32(ns % 1000000000ULL)};
        ret = mem.put(a1, ts) ? 0 : -L_EFAULT;
        break;
    }
    case 264: {  // clock_getres
        const s32 ts[2] = {0, 1};
        ret = (!a1 || mem.put(a1, ts)) ? 0 : -L_EFAULT;
        break;
    }
    case 78: {  // gettimeofday
        const u64 ns = realtime_ns();
        const s32 tv[2] = {s32(ns / 1000000000ULL), s32((ns % 1000000000ULL) / 1000)};
        ret = (!a0 || mem.put(a0, tv)) ? 0 : -L_EFAULT;
        break;
    }
    case 162: ret = sleep_ts(a0); break;  // nanosleep
    case 265: {  // clock_nanosleep(clk, flags, req, rem)
        if (a1 & 1) {  // TIMER_ABSTIME
            s32 ts[2];
            if (!mem.get(a2, ts)) { ret = -L_EFAULT; break; }
            const s64 target = s64(ts[0]) * 1000000000 + ts[1];
            const s64 now = s64(clock_ns(int(a0)));
            if (target > now) sleep_ns(u64(target - now));
            ret = 0;
        } else {
            ret = sleep_ts(a2);
        }
        break;
    }
    case 43: {  // times
        const u64 cpu = clock_ns(2) / 10000000ULL;
        const u32 tms[4] = {u32(cpu), 0, 0, 0};
        if (a0) mem.copy_out(a0, tms, 16);
        ret = s64(u32(mono_ns() / 10000000ULL));
        break;
    }
    case 158: SwitchToThread(); ret = 0; break;  // sched_yield
    case 240: ret = futex_op(*this, a0, int(a1), a2, a3, a4, a5); break;

    // ---- system information
    case 122: {  // uname
        char u[390] = {};
        const char* f[6] = {"Linux", "spike2", "4.1.15", "#1 SMP PREEMPT", "armv7l", "(none)"};
        for (int i = 0; i < 6; i++) strncpy(u + i * 65, f[i], 64);
        ret = mem.copy_out(a0, u, sizeof u) ? 0 : -L_EFAULT;
        break;
    }
    case 191: case 76: {  // ugetrlimit / getrlimit
        u32 rl[2] = {0xffffffff, 0xffffffff};
        if (a0 == 3) rl[0] = 8 << 20;       // RLIMIT_STACK
        if (a0 == 7) rl[0] = rl[1] = 4096;  // RLIMIT_NOFILE
        ret = mem.put(a1, rl) ? 0 : -L_EFAULT;
        break;
    }
    case 75: ret = 0; break;  // setrlimit
    case 369: {  // prlimit64(pid, res, new, old)
        if (a3) {
            u64 rl[2] = {~0ULL, ~0ULL};
            if (a1 == 3) rl[0] = 8 << 20;
            if (a1 == 7) rl[0] = rl[1] = 4096;
            if (!mem.put(a3, rl)) { ret = -L_EFAULT; break; }
        }
        ret = 0;
        break;
    }
    case 116: {  // sysinfo
        u32 si[16] = {};
        si[0] = u32(mono_ns() / 1000000000ULL);
        si[4] = 1024u << 20;  // totalram
        si[5] = 512u << 20;   // freeram
        si[10] = 1;           // procs (u16 in the low half)
        si[13] = 1;           // mem_unit
        ret = mem.copy_out(a0, si, 64) ? 0 : -L_EFAULT;
        break;
    }
    case 77: {  // getrusage
        u32 ru[18] = {};
        const u64 us = clock_ns(a0 == 1 ? 3 : 2) / 1000;  // RUSAGE_THREAD = 1
        ru[0] = u32(us / 1000000);
        ru[1] = u32(us % 1000000);
        ret = mem.copy_out(a1, ru, sizeof ru) ? 0 : -L_EFAULT;
        break;
    }
    case 242: {  // sched_getaffinity(pid, size, mask)
        const u32 mask = 0xf;
        if (a1 < 4) { ret = -L_EINVAL; break; }
        std::vector<u8> z(a1, 0);
        memcpy(z.data(), &mask, 4);
        ret = mem.copy_out(a2, z.data(), a1) ? 4 : -L_EFAULT;
        break;
    }
    case 241: ret = 0; break;  // sched_setaffinity
    case 159: ret = (a0 == 1 || a0 == 2) ? 99 : 0; break;  // sched_get_priority_max
    case 160: ret = (a0 == 1 || a0 == 2) ? 1 : 0; break;   // sched_get_priority_min
    case 154: case 155: case 156: case 157: ret = 0; break;  // sched_set/getparam, set/getscheduler
    case 96: ret = 20; break;  // getpriority
    case 97: case 34: ret = 0; break;  // setpriority, nice

    default:
        break;
    }

    if (strace || (g_verbose && ret == -L_ENOSYS)) {
        const char* n = syscall_name(nr);
        char nb[16];
        if (!n) { snprintf(nb, sizeof nb, "syscall_%u", nr); n = nb; }
        const std::string ps = s1.empty() ? "" : " \"" + s1 + "\"" + (s2.empty() ? "" : " \"" + s2 + "\"");
        if (ret == NORET) logf("%u %s(%#x, %#x, %#x, %#x)%s\n", t.tid, n, a0, a1, a2, a3, ps.c_str());
        else logf("%u %s(%#x, %#x, %#x, %#x)%s = %lld%s\n", t.tid, n, a0, a1, a2, a3, ps.c_str(), (long long)ret,
                  (ret == -L_ENOSYS && !syscall_name(nr)) ? "  <- not implemented" : "");
    }
    return ret;
}
}  // namespace unspike
