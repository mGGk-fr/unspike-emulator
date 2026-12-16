// loader.cpp - ELF32 (armhf) loading, initial stack, kuser helper page.
#include <random>

#include "unspike.h"

namespace unspike {
#pragma pack(push, 1)
struct Ehdr {
    u8 ident[16];
    u16 type, machine;
    u32 version, entry, phoff, shoff, flags;
    u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct Phdr {
    u32 type, offset, vaddr, paddr, filesz, memsz, flags, align;
};
#pragma pack(pop)
enum { PT_LOAD = 1, PT_INTERP = 3, PT_PHDR = 6, ET_EXEC = 2, ET_DYN = 3, EM_ARM = 40 };

static int read_file(Process& p, const std::string& path, std::vector<u8>& out) {
    FilePtr f;
    int r = p.vfs.open(path, 0, 0, f);
    if (r < 0) return r;
    Stat st;
    f->fstat(st);
    out.resize(size_t(st.size));
    s64 n = f->pread(out.data(), u32(out.size()), 0);
    if (n != st.size) return -L_EIO;
    return 0;
}

struct Image {
    u32 load_bias = 0, entry = 0, phdr = 0, phnum = 0, phent = 0, end = 0;
    std::string interp;
};

static int load_image(Process& p, const std::string& path, Image& img) {
    std::vector<u8> f;
    int r = read_file(p, path, f);
    if (r < 0) return r;
    if (f.size() < sizeof(Ehdr)) return -L_EINVAL;
    Ehdr eh;
    memcpy(&eh, f.data(), sizeof eh);
    if (memcmp(eh.ident, "\x7f" "ELF", 4) || eh.ident[4] != 1 || eh.machine != EM_ARM) return -L_EINVAL;
    if (eh.type != ET_EXEC && eh.type != ET_DYN) return -L_EINVAL;
    if (u64(eh.phoff) + u64(eh.phnum) * sizeof(Phdr) > f.size()) return -L_EINVAL;
    std::vector<Phdr> ph(eh.phnum);
    memcpy(ph.data(), f.data() + eh.phoff, eh.phnum * sizeof(Phdr));

    u32 lo = 0xffffffff, hi = 0;
    for (auto& h : ph) {
        if (h.type == PT_INTERP) img.interp.assign(reinterpret_cast<char*>(f.data() + h.offset), strnlen(reinterpret_cast<char*>(f.data() + h.offset), h.filesz));
        if (h.type != PT_LOAD) continue;
        lo = std::min(lo, h.vaddr & ~(PAGE - 1));
        hi = std::max(hi, h.vaddr + h.memsz);
    }
    if (lo >= hi) return -L_EINVAL;
    const u32 span = ((hi + PAGE - 1) & ~(PAGE - 1)) - lo;
    // map the whole span read-write, fill it, then apply segment protections
    s64 at = p.mem.map(eh.type == ET_EXEC ? lo : 0, span, P_R | P_W, eh.type == ET_EXEC);
    if (at < 0) return int(at);
    img.load_bias = u32(at) - lo;
    std::vector<int> prot(span / PAGE, 0);
    for (auto& h : ph) {
        if (h.type != PT_LOAD) continue;
        if (u64(h.offset) + h.filesz > f.size()) return -L_EINVAL;
        memcpy(p.mem.ptr(img.load_bias + h.vaddr), f.data() + h.offset, h.filesz);
        const int pr = ((h.flags & 4) ? P_R : 0) | ((h.flags & 2) ? P_W : 0) | ((h.flags & 1) ? P_X : 0);
        for (u32 a = h.vaddr & ~(PAGE - 1); a < h.vaddr + h.memsz; a += PAGE) prot[(a - lo) / PAGE] |= pr;
        if (h.offset <= eh.phoff && eh.phoff < h.offset + h.filesz) img.phdr = img.load_bias + h.vaddr + (eh.phoff - h.offset);
    }
    for (auto& h : ph)
        if (h.type == PT_PHDR) img.phdr = img.load_bias + h.vaddr;
    for (u32 i = 0; i < prot.size(); i++)
        if (prot[i] != (P_R | P_W)) p.mem.protect(u32(at) + i * PAGE, PAGE, prot[i]);
    img.entry = img.load_bias + eh.entry;
    img.phnum = eh.phnum;
    img.phent = eh.phentsize;
    img.end = img.load_bias + hi;
    return 0;
}

int load_program(Process& p, const std::string& path, LoadInfo& li) {
    Image prog;
    int r = load_image(p, path, prog);
    if (r < 0) return r;
    li.prog_entry = prog.entry;
    li.entry = prog.entry;
    li.phdr = prog.phdr;
    li.phnum = prog.phnum;
    li.phent = prog.phent;
    li.brk = (prog.end + PAGE - 1) & ~(PAGE - 1);
    if (!prog.interp.empty()) {
        Image in;
        if ((r = load_image(p, prog.interp, in)) < 0) {
            logf("[unspike] cannot load interpreter %s (%d)\n", prog.interp.c_str(), r);
            return r;
        }
        li.entry = in.entry;
        li.interp_base = in.load_bias;
    }
    p.mem.set_brk_base(li.brk);
    return 0;
}

u32 build_stack(Process& p, const LoadInfo& li, const std::vector<std::string>& argv,
                const std::vector<std::string>& envp, const std::string& execfn) {
    constexpr u32 STACK_SIZE = 8 << 20;
    const u32 top = Memory::STACK_TOP;
    if (p.mem.map(top - STACK_SIZE, STACK_SIZE, P_R | P_W, true) < 0) fatal("cannot map the stack");
    u32 sp = top;
    auto push_bytes = [&](const void* d, u32 n) {
        sp -= n;
        memcpy(p.mem.ptr(sp), d, n);
        return sp;
    };
    auto push_str = [&](const std::string& s) { return push_bytes(s.c_str(), u32(s.size() + 1)); };
    const u32 execfn_p = push_str(execfn);
    const u32 platform_p = push_str("v7l");
    u8 rnd[16];
    std::random_device rd;
    for (auto& b : rnd) b = u8(rd());
    const u32 random_p = push_bytes(rnd, 16);
    std::vector<u32> envp_p, argv_p;
    for (auto& e : envp) envp_p.push_back(push_str(e));
    for (auto& a : argv) argv_p.push_back(push_str(a));
    // HWCAP of an i.MX6 (Cortex-A9): SWP HALF THUMB FAST_MULT VFP EDSP NEON VFPv3 TLS VFPD32
    constexpr u32 HWCAP = 1 | 2 | 4 | 16 | 64 | 128 | 4096 | 8192 | 32768 | (1u << 19);
    std::vector<u32> aux = {
        3, li.phdr, 4, li.phent, 5, li.phnum, 6, PAGE, 7, li.interp_base, 8, 0, 9, li.prog_entry,
        11, 0, 12, 0, 13, 0, 14, 0, 16, HWCAP, 17, 100, 15, platform_p, 23, 0, 25, random_p,
        26, 0, 31, execfn_p, 0, 0,
    };
    const u32 words = 1 + u32(argv_p.size()) + 1 + u32(envp_p.size()) + 1 + u32(aux.size());
    sp = (sp - words * 4) & ~15u;
    u32 w = sp;
    auto put = [&](u32 v) { memcpy(p.mem.ptr(w), &v, 4); w += 4; };
    put(u32(argv_p.size()));
    for (u32 a : argv_p) put(a);
    put(0);
    for (u32 e : envp_p) put(e);
    put(0);
    for (u32 a : aux) put(a);
    return sp;
}

// The kernel's kuser helpers, as ARM code at their fixed addresses.
void map_vector_page(Process& p) {
    const u32 vp = 0xffff0000;
    if (p.mem.map(vp, PAGE, P_R | P_W, true) < 0) fatal("cannot map the vector page");
    auto put = [&](u32 addr, std::initializer_list<u32> words) {
        for (u32 v : words) { memcpy(p.mem.ptr(addr), &v, 4); addr += 4; }
    };
    put(0xffff0fa0, {0xf57ff05b, 0xe12fff1e});  // __kuser_memory_barrier: dmb ish; bx lr
    put(0xffff0fc0, {                             // __kuser_cmpxchg(old r0, new r1, ptr r2)
        0xe1923f9f,  // 1: ldrex r3, [r2]
        0xe0533000,  //    subs r3, r3, r0
        0x01823f91,  //    strexeq r3, r1, [r2]
        0x03330001,  //    teqeq r3, #1
        0x0afffffa,  //    beq 1b
        0xe2730000,  //    rsbs r0, r3, #0
        0xe12fff1e,  //    bx lr
    });
    put(0xffff0fe0, {0xee1d0f70, 0xe12fff1e});  // __kuser_get_tls: mrc p15,0,r0,c13,c0,3; bx lr
    put(0xffff0ffc, {3});                        // __kuser_helper_version
    p.mem.protect(vp, PAGE, P_R | P_X);
}
}  // namespace unspike
