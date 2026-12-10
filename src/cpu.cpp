// cpu.cpp - guest threads on dynarmic: memory callbacks, CP15 (TLS), the
// process / thread bookkeeping.
#include <windows.h>

#include <thread>

#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/A32/config.h>
#include <dynarmic/interface/A32/coprocessor.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include "perf.h"
#include "unspike.h"

namespace unspike {
using Dynarmic::A32::CoprocReg;
thread_local Thread* t_current = nullptr;

// Coprocessor access as user mode sees it. CP15: the TLS registers, the legacy
// barriers and the generic timer's virtual counter. Anything else would be a
// SIGILL on the real machine; dynarmic cannot raise one from here, so it is
// logged and reads as zero.
class Coproc final : public Dynarmic::A32::Coprocessor {
public:
    Coproc(Thread& t, unsigned num) : t_(t), num_(num) {}
    std::optional<Callback> CompileInternalOperation(bool two, unsigned opc1, CoprocReg CRd, CoprocReg CRn, CoprocReg CRm, unsigned opc2) override {
        refuse("cdp", two, opc1, unsigned(CRn), unsigned(CRm), opc2, unsigned(CRd));
        return Callback{&noop, std::nullopt};
    }
    CallbackOrAccessOneWord CompileSendOneWord(bool two, unsigned opc1, CoprocReg CRn, CoprocReg CRm, unsigned opc2) override {
        if (num_ == 15 && !two && opc1 == 0) {
            if (CRn == CoprocReg::C7) return Callback{&noop, std::nullopt};  // CP15 dmb / dsb / isb
            if (CRn == CoprocReg::C13 && CRm == CoprocReg::C0 && opc2 == 2) return &t_.tls_rw;
        }
        refuse("mcr", two, opc1, unsigned(CRn), unsigned(CRm), opc2);
        return Callback{&noop, std::nullopt};
    }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool two, unsigned opc, CoprocReg CRm) override {
        refuse("mcrr", two, opc, 0, unsigned(CRm), 0);
        return Callback{&noop, std::nullopt};
    }
    CallbackOrAccessOneWord CompileGetOneWord(bool two, unsigned opc1, CoprocReg CRn, CoprocReg CRm, unsigned opc2) override {
        if (num_ == 15 && !two && opc1 == 0 && CRn == CoprocReg::C13 && CRm == CoprocReg::C0) {
            if (opc2 == 3) return &t_.tls;
            if (opc2 == 2) return &t_.tls_rw;
        }
        refuse("mrc", two, opc1, unsigned(CRn), unsigned(CRm), opc2);
        return Callback{&noop, std::nullopt};
    }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool two, unsigned opc, CoprocReg CRm) override {
        if (num_ == 15 && !two && CRm == CoprocReg::C14 && (opc == 0 || opc == 1))  // CNTPCT / CNTVCT
            return Callback{&counter, std::nullopt};
        refuse("mrrc", two, opc, 0, unsigned(CRm), 0);
        return Callback{&noop, std::nullopt};
    }
    std::optional<Callback> CompileLoadWords(bool two, bool, CoprocReg CRd, std::optional<std::uint8_t>) override {
        refuse("ldc", two, 0, 0, 0, 0, unsigned(CRd));
        return Callback{&noop, std::nullopt};
    }
    std::optional<Callback> CompileStoreWords(bool two, bool, CoprocReg CRd, std::optional<std::uint8_t>) override {
        refuse("stc", two, 0, 0, 0, 0, unsigned(CRd));
        return Callback{&noop, std::nullopt};
    }
private:
    void refuse(const char* op, bool two, unsigned opc1, unsigned crn, unsigned crm, unsigned opc2, unsigned crd = 0) {
        logf("[unspike] tid %u: %s%s p%u, %u, c%u, c%u, %u (crd c%u) - not implemented, reads as 0\n", t_.tid, op,
             two ? "2" : "", num_, opc1, crn, crm, opc2, crd);
    }
    static std::uint64_t noop(void*, std::uint32_t, std::uint32_t) { return 0; }
    static std::uint64_t counter(void*, std::uint32_t, std::uint32_t) { return mono_ns() / 1000 * 24; }  // 24 MHz
    Thread& t_;
    unsigned num_;
};

static const char* exc_name(Dynarmic::A32::Exception e) {
    using E = Dynarmic::A32::Exception;
    switch (e) {
    case E::UndefinedInstruction: return "undefined instruction";
    case E::UnpredictableInstruction: return "unpredictable instruction";
    case E::DecodeError: return "decode error";
    case E::Breakpoint: return "breakpoint";
    case E::NoExecuteFault: return "no-execute fault";
    default: return "exception";
    }
}



struct Thread::Impl final : Dynarmic::A32::UserCallbacks {
    Thread& t;
    Process& p;
    u8* base;
    std::unique_ptr<Dynarmic::A32::Jit> jit;
    explicit Impl(Thread& th) : t(th), p(th.proc), base(th.proc.mem.base()) {}

    [[noreturn]] void fault(u32 addr, bool write) {
        const auto& r = jit->Regs();
        fatal("tid %u: SIGSEGV %s %08x (pc~%08x lr %08x sp %08x)", t.tid, write ? "writing" : "reading", addr, r[15], r[14], r[13]);
    }
    template <class T> T rd(u32 a) {
        if (!p.mem.check(a, sizeof(T), P_R)) fault(a, false);
        T v;
        memcpy(&v, base + a, sizeof v);
        return v;
    }
    template <class T> void wr(u32 a, T v) {
        if (!p.mem.check(a, sizeof(T), P_W)) fault(a, true);
        memcpy(base + a, &v, sizeof v);
    }
    std::optional<u32> MemoryReadCode(u32 a) override {
        if (!p.mem.check(a, 4, P_X)) return std::nullopt;
        u32 v;
        memcpy(&v, base + a, 4);
        return v;
    }
    u8 MemoryRead8(u32 a) override { return rd<u8>(a); }
    u16 MemoryRead16(u32 a) override { return rd<u16>(a); }
    u32 MemoryRead32(u32 a) override { return rd<u32>(a); }
    u64 MemoryRead64(u32 a) override { return rd<u64>(a); }
    void MemoryWrite8(u32 a, u8 v) override { wr(a, v); }
    void MemoryWrite16(u32 a, u16 v) override { wr(a, v); }
    void MemoryWrite32(u32 a, u32 v) override { wr(a, v); }
    void MemoryWrite64(u32 a, u64 v) override { wr(a, v); }
    bool MemoryWriteExclusive8(u32 a, u8 v, u8 e) override {
        if (!p.mem.check(a, 1, P_W)) fault(a, true);
        return _InterlockedCompareExchange8(reinterpret_cast<volatile char*>(base + a), char(v), char(e)) == char(e);
    }
    bool MemoryWriteExclusive16(u32 a, u16 v, u16 e) override {
        if (!p.mem.check(a, 2, P_W)) fault(a, true);
        return InterlockedCompareExchange16(reinterpret_cast<volatile SHORT*>(base + a), SHORT(v), SHORT(e)) == SHORT(e);
    }
    bool MemoryWriteExclusive32(u32 a, u32 v, u32 e) override {
        if (!p.mem.check(a, 4, P_W)) fault(a, true);
        return InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(base + a), LONG(v), LONG(e)) == LONG(e);
    }
    bool MemoryWriteExclusive64(u32 a, u64 v, u64 e) override {
        if (!p.mem.check(a, 8, P_W)) fault(a, true);
        return InterlockedCompareExchange64(reinterpret_cast<volatile LONG64*>(base + a), LONG64(v), LONG64(e)) == LONG64(e);
    }
    void InterpreterFallback(u32 pc, size_t n) override {
        fatal("tid %u: interpreter fallback at %08x (%zu instructions) - not supported", t.tid, pc, n);
    }
    void CallSVC(u32) override {
        if (perf::g_on) {  // the monitor: calls and time per syscall
            const u32 nr = jit->Regs()[7];
            const u64 t0 = perf::ticks();
            const s64 r = p.syscall(t);
            perf::syscall_done(nr, t0);
            if (r != NORET) jit->Regs()[0] = u32(r);
            return;
        }
        const s64 r = p.syscall(t);
        if (r != NORET) jit->Regs()[0] = u32(r);
    }
    void ExceptionRaised(u32 pc, Dynarmic::A32::Exception e) override {
        using E = Dynarmic::A32::Exception;
        if (e == E::Yield || e == E::WaitForEvent || e == E::WaitForInterrupt || e == E::SendEvent ||
            e == E::SendEventLocal || e == E::PreloadData || e == E::PreloadDataWithIntentToWrite ||
            e == E::PreloadInstruction) {
            jit->Regs()[15] = pc + ((jit->Cpsr() & 0x20) ? 2 : 4);
            return;
        }
        u32 insn = 0;
        if (p.mem.check(pc, 4, P_R)) memcpy(&insn, base + pc, 4);
        fatal("tid %u: %s at %08x (%s, word %08x, lr %08x)", t.tid, exc_name(e), pc,
              (jit->Cpsr() & 0x20) ? "thumb" : "arm", insn, jit->Regs()[14]);
    }
    void AddTicks(u64) override {}
    u64 GetTicksRemaining() override { return 1ULL << 40; }
};

Thread::Thread(Process& p, size_t id) : proc(p), cpu_id(id), impl(std::make_unique<Impl>(*this)) {
    Dynarmic::A32::UserConfig c;
    c.callbacks = impl.get();
    c.processor_id = id;
    c.global_monitor = static_cast<Dynarmic::ExclusiveMonitor*>(p.monitor);
    c.arch_version = Dynarmic::A32::ArchVersion::v7;
    c.fastmem_pointer = reinterpret_cast<uintptr_t>(p.mem.base());
    c.fastmem_exclusive_access = true;
    c.enable_cycle_counting = false;
    c.define_unpredictable_behaviour = true;
    c.code_cache_size = 64 * 1024 * 1024;
    for (unsigned n = 0; n < 16; n++)
        if (n != 10 && n != 11)  // VFP / NEON are dynarmic's own
            c.coprocessors[n] = std::make_shared<Coproc>(*this, n);
    impl->jit = std::make_unique<Dynarmic::A32::Jit>(c);
}

Thread::~Thread() {
    if (host) CloseHandle(static_cast<HANDLE>(host));
}

// The host thread's description, which debuggers and the performance monitor
// show: the game's name for the thread, the main thread "main", else "(unnamed)".
// Called with proc.thr_mu held (name and host are guarded by it).
void Thread::describe() {
    const std::string n = !name.empty() ? name : tid == proc.pid ? "main" : "(unnamed)";
    perf::name_thread(host, L"guest " + widen(n) + L" [" + std::to_wstring(tid) + L"]");
}

void Process::set_thread_name(u32 tid, const std::string& name) {
    std::lock_guard lk(thr_mu);  // held throughout: the thread may end (and be freed) meanwhile
    auto it = threads.find(tid);
    if (it == threads.end()) return;
    it->second->name = name;
    it->second->describe();
}

std::string Process::thread_name(u32 tid) {
    std::lock_guard lk(thr_mu);
    auto it = threads.find(tid);
    return it == threads.end() ? std::string() : it->second->name;
}

u32* Thread::regs() { return impl->jit->Regs().data(); }
u32* Thread::ext_regs() { return impl->jit->ExtRegs().data(); }
u32 Thread::cpsr() { return impl->jit->Cpsr(); }
void Thread::set_cpsr(u32 v) { impl->jit->SetCpsr(v); }
u32 Thread::fpscr() { return impl->jit->Fpscr(); }
void Thread::set_fpscr(u32 v) { impl->jit->SetFpscr(v); }
void Thread::halt() { impl->jit->HaltExecution(); }

void Thread::run() {
    t_current = this;
    {  // this host thread, for its name (a pooled Thread runs on a new host thread each time)
        HANDLE h = nullptr;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                        THREAD_SET_LIMITED_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, FALSE, 0);
        std::lock_guard lk(proc.thr_mu);
        if (host) CloseHandle(static_cast<HANDLE>(host));
        host = h;
        describe();
    }
    while (!exited && !proc.exiting) {
        impl->jit->Run();
        impl->jit->ClearHalt();
    }
}

static std::mutex g_cpu_mu;
static std::vector<bool> g_cpu_used(MAX_CPUS, false);

static size_t alloc_cpu() {
    std::lock_guard lk(g_cpu_mu);
    for (size_t i = 0; i < MAX_CPUS; i++)
        if (!g_cpu_used[i]) { g_cpu_used[i] = true; return i; }
    fatal("more than %zu live guest threads", MAX_CPUS);
}

static void free_cpu(size_t i) {
    std::lock_guard lk(g_cpu_mu);
    g_cpu_used[i] = false;
}

Process::Process() {
    if (!mem.init()) fatal("cannot reserve the 4 GiB guest address space");
    monitor = new Dynarmic::ExclusiveMonitor(MAX_CPUS);
    mem.on_invalidate = [this](u32 a, u32 l) { invalidate_code(a, l); };
    fds.resize(3);
    cloexec.resize(3, false);
}

Process::~Process() = default;

// A thread that ended is kept, jit included, and the next clone takes it: its
// code cache is already compiled. Games that start a short thread at every
// expiry of a SIGEV_THREAD timer (dozens a second) would otherwise compile the
// same code again for each one. The Thread object itself is reused, not only
// its jit: the compiled code holds pointers into it (the TLS registers).
static constexpr size_t THREAD_POOL_MAX = 32;

void Thread::reset_for_reuse() {
    tls = tls_rw = 0;
    clear_child_tid = robust_list = 0;
    sigmask = 0;
    {
        std::lock_guard lk(sig_mu);
        pending.clear();
    }
    waiting_set = 0;
    halt_req = false;
    exited = false;
    name.clear();  // (under thr_mu: new_thread holds it)
    impl->jit->Reset();
    impl->jit->ClearExclusiveState();
}

Thread* Process::new_thread() {
    std::unique_lock lk(thr_mu);
    Thread* t;
    if (!thread_pool.empty()) {
        // in one hold of thr_mu, from the pool to threads: no code invalidation
        // can miss its jit in between
        t = thread_pool.back();
        thread_pool.pop_back();
        t->reset_for_reuse();
        perf::count(perf::THR_REUSE);
    } else {
        lk.unlock();
        t = new Thread(*this, alloc_cpu());
        lk.lock();
        perf::count(perf::THR_NEW);
    }
    t->tid = next_tid++;
    threads[t->tid] = t;
    live_threads++;
    return t;
}

void Process::invalidate_code(u32 a, u32 l) {
    perf::count(perf::INVAL);
    perf::count(perf::INVAL_BYTES, l);
    std::lock_guard lk(thr_mu);
    for (auto& [tid, t] : threads) t->impl->jit->InvalidateCacheRange(a, l);
    for (Thread* t : thread_pool) t->impl->jit->InvalidateCacheRange(a, l);
}

void Thread::start_host_thread() {
    std::thread([this] {
        run();
        Process& p = proc;
        bool kept = false;
        {
            std::lock_guard lk(p.thr_mu);
            p.threads.erase(tid);
            if (p.thread_pool.size() < THREAD_POOL_MAX) {
                p.thread_pool.push_back(this);  // from here on, another clone may take it
                kept = true;
            }
        }
        if (!kept) {
            free_cpu(cpu_id);
            delete this;
        }
        if (--p.live_threads == 0 && !p.exiting) {
            p.exiting = true;
            fflush(stdout);
            ExitProcess(UINT(p.exit_code.load()));
        }
    }).detach();
}

int Process::run_main(u32 entry, u32 sp) {
    Thread* t = new_thread();
    pid = t->tid;
    u32* r = t->regs();
    r[13] = sp;
    r[15] = entry & ~1u;
    t->set_cpsr(0x10 | ((entry & 1) ? 0x20 : 0));
    t->run();
    // the main thread called exit(): the process lives on while others run
    {
        std::lock_guard lk(thr_mu);
        threads.erase(t->tid);
    }
    if (--live_threads == 0 || exiting) return exit_code;
    while (!exiting && live_threads > 0) Sleep(10);
    return exit_code;
}
}  // namespace unspike
