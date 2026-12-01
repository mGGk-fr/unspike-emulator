// memory.cpp - the guest's 32-bit address space: private pages and shared file views.
#include <windows.h>

#include <cstdio>

#include "unspike.h"

namespace unspike {
static constexpr u64 SPACE = 1ULL << 32;
static constexpr u64 SLACK = 1ULL << 16;  // unaligned accesses at the very top

static DWORD host_prot(int prot) {
    if (prot & P_W) return PAGE_READWRITE;
    if (prot & (P_R | P_X)) return PAGE_READONLY;
    return PAGE_NOACCESS;
}

// debugging aid: the last operation that touched each page
struct PageOp { u32 tid; char op; u32 ms; };
static std::vector<PageOp> g_ops;
static void note(u32 addr, u32 len, char op) {
    if (g_ops.empty()) return;
    const u32 tid = t_current ? t_current->tid : 0, ms = u32(mono_ns() / 1000000);
    for (u32 p = addr / PAGE, e = u32((u64(addr) + len) / PAGE); p < e; p++) g_ops[p] = {tid, op, ms};
}
std::string page_debug(Memory& m, u32 g) {
    const PageOp& o = g_ops[g / PAGE];
    char b[160];
    snprintf(b, sizeof b, "page %08x info %02x, last op '%c' by tid %u %u ms ago", g & ~(PAGE - 1),
             m.mapped(g) ? (0x80 | m.page_prot(g)) : 0, o.op ? o.op : '-', o.tid, u32(mono_ns() / 1000000) - o.ms);
    return b;
}

static u32 page_up(u64 v) { return u32((v + PAGE - 1) & ~u64(PAGE - 1)); }

// The range is reserved as one placeholder, split in three: the two ends are
// turned into ordinary reservations, the middle stays placeholders for views.
bool Memory::init() {
    const HANDLE self = GetCurrentProcess();
    base_ = static_cast<u8*>(VirtualAlloc2(self, nullptr, SPACE + SLACK, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
                                           PAGE_NOACCESS, nullptr, 0));
    if (!base_) return false;
    if (!VirtualFree(base_, POOL_LO, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) ||
        !VirtualFree(base_ + POOL_LO, POOL_HI - POOL_LO, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
        fatal("cannot split the guest address space (%lu)", GetLastError());
    if (!VirtualAlloc2(self, base_, POOL_LO, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0) ||
        !VirtualAlloc2(self, base_ + POOL_HI, SPACE + SLACK - POOL_HI, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER,
                       PAGE_NOACCESS, nullptr, 0))
        fatal("cannot reserve the guest address space (%lu)", GetLastError());
    info_.assign(SPACE / PAGE, 0);
    g_ops.assign(SPACE / PAGE, PageOp{});
    return true;
}

// Views of host files, placed first-fit in the pool. Each view occupies a
// placeholder of exactly its size; free space is kept as placeholders that are
// split on map and coalesced again on unmap.
s64 Memory::map_shared(u32 len, int prot, void* file, u64 off) {
    std::lock_guard lk(mu);
    len = page_up(len);
    if (!len || (off & 0xffff)) return -L_ENODEV;  // file offsets: 64 KiB granularity on Windows
    LARGE_INTEGER fsize;
    if (!GetFileSizeEx(HANDLE(file), &fsize) || u64(fsize.QuadPart) < off + len) return -L_ENODEV;
    const u32 n = len / PAGE;
    u32 run = 0, at = 0;
    for (u32 p = POOL_LO / PAGE; p < POOL_HI / PAGE; p++) {
        run = (info_[p] & MAPPED) ? 0 : run + 1;
        if (run == n) { at = (p + 1 - n) * PAGE; break; }
    }
    if (!at) return -L_ENOMEM;
    // the free placeholder starting at `at` (free runs are single placeholders)
    u32 end = at;
    while (end < POOL_HI && !(info_[end / PAGE] & MAPPED)) end += PAGE;
    const DWORD sprot = (prot & P_W) ? PAGE_READWRITE : PAGE_READONLY;
    HANDLE sec = CreateFileMappingW(HANDLE(file), nullptr, sprot, 0, 0, nullptr);
    if (!sec) return -L_ENODEV;
    if (end - at > len && !VirtualFree(base_ + at, len, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
        CloseHandle(sec);
        logf("[unspike] pool split at %08x+%x failed (%lu)\n", at, len, GetLastError());
        return -L_ENODEV;
    }
    void* v = MapViewOfFile3(sec, GetCurrentProcess(), base_ + at, off, len, MEM_REPLACE_PLACEHOLDER,
                             host_prot(prot) == PAGE_NOACCESS ? PAGE_READONLY : host_prot(prot), nullptr, 0);
    CloseHandle(sec);  // the view keeps the section alive
    if (!v) {
        logf("[unspike] file view at %08x+%x failed (%lu)\n", at, len, GetLastError());
        return -L_ENODEV;
    }
    note(at, len, 's');
    memset(&info_[at / PAGE], u8(MAPPED | COMMITTED | SHARED | (prot & 7)), n);
    if (!(prot & 7)) {
        DWORD old;
        VirtualProtect(base_ + at, len, PAGE_NOACCESS, &old);
    }
    views_[at] = {len};
    return at;
}

void Memory::unmap_view(u32 addr) {
    auto it = views_.find(addr);
    if (it == views_.end()) return;
    const u32 len = it->second.len;
    views_.erase(it);
    if (!UnmapViewOfFile2(GetCurrentProcess(), base_ + addr, MEM_PRESERVE_PLACEHOLDER))
        fatal("unmap of the file view at %08x failed (%lu)", addr, GetLastError());
    memset(&info_[addr / PAGE], 0, len / PAGE);
    // merge with the free placeholders around it
    u32 lo = addr, hi = addr + len;
    while (lo > POOL_LO && !(info_[lo / PAGE - 1] & MAPPED)) lo -= PAGE;
    while (hi < POOL_HI && !(info_[hi / PAGE] & MAPPED)) hi += PAGE;
    if (hi - lo > len) VirtualFree(base_ + lo, hi - lo, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS);
    if (on_invalidate) on_invalidate(addr, len);
}

u32 Memory::find_free(u32 len) const {
    const u32 n = len / PAGE;
    u32 run = 0;
    for (u32 p = MMAP_TOP / PAGE; p-- > MMAP_FLOOR / PAGE;) {
        if (info_[p] & MAPPED) {
            run = 0;
            continue;
        }
        if (++run == n) return p * PAGE;
    }
    return 0;
}

// fresh pages: committed (zero-filled) unless PROT_NONE
void Memory::set_pages(u32 addr, u32 len, int prot) {
    if (prot) {
        if (!VirtualAlloc(base_ + addr, len, MEM_COMMIT, host_prot(prot)))
            fatal("commit %08x+%x failed (%lu)", addr, len, GetLastError());
    }
    note(addr, len, 'm');
    const u8 v = u8(MAPPED | (prot ? COMMITTED : 0) | (prot & 7));
    memset(&info_[addr / PAGE], v, len / PAGE);
}

s64 Memory::map(u32 addr, u32 len, int prot, bool fixed) {
    std::lock_guard lk(mu);
    if (len == 0) return -L_EINVAL;
    const u64 l = page_up(len);
    if (l == 0 || l > SPACE) return -L_ENOMEM;
    len = u32(l);
    if (fixed) {
        if (addr & (PAGE - 1)) return -L_EINVAL;
        if (u64(addr) + len > SPACE || in_pool(addr, len)) return -L_ENOMEM;  // the pool only holds views
        unmap(addr, len);
    } else {
        bool hint_ok = addr && !(addr & (PAGE - 1)) && u64(addr) + len <= MMAP_TOP && !in_pool(addr, len);
        for (u32 p = addr / PAGE; hint_ok && p < (addr + len) / PAGE; p++)
            if (info_[p] & MAPPED) hint_ok = false;
        if (!hint_ok) addr = find_free(len);
        if (!addr) return -L_ENOMEM;
    }
    set_pages(addr, len, prot);
    return addr;
}

int Memory::unmap(u32 addr, u32 len) {
    std::lock_guard lk(mu);
    if (addr & (PAGE - 1)) return -L_EINVAL;
    len = page_up(len);
    if (u64(addr) + len > SPACE) return -L_EINVAL;
    // file views go as a whole (Windows cannot unmap part of one)
    if (in_pool(addr, len) && !views_.empty()) {
        auto it = views_.upper_bound(addr);
        if (it != views_.begin()) --it;
        while (it != views_.end() && it->first < u64(addr) + len) {
            const u32 at = it->first, vl = it->second.len;
            ++it;
            if (u64(at) + vl > addr) {
                if (at < addr || u64(at) + vl > u64(addr) + len)
                    logf("[unspike] partial munmap of the file view at %08x: whole view unmapped\n", at);
                unmap_view(at);
            }
        }
    }
    bool any = false;
    note(addr, len, 'u');
    for (u32 p = addr / PAGE, e = p + len / PAGE; p < e; p++) {
        if (info_[p] & SHARED) continue;
        if (info_[p] & COMMITTED) VirtualFree(base_ + u64(p) * PAGE, PAGE, MEM_DECOMMIT);
        if (info_[p] & MAPPED) any = true;
        info_[p] = 0;
    }
    if (any && on_invalidate) on_invalidate(addr, len);
    return 0;
}

int Memory::protect(u32 addr, u32 len, int prot) {
    std::lock_guard lk(mu);
    if (addr & (PAGE - 1)) return -L_EINVAL;
    len = page_up(len);
    if (u64(addr) + len > SPACE) return -L_ENOMEM;
    const u32 p0 = addr / PAGE, e = p0 + len / PAGE;
    for (u32 p = p0; p < e; p++)
        if (!(info_[p] & MAPPED)) return -L_ENOMEM;
    bool was_exec = false;
    note(addr, len, 'p');
    for (u32 p = p0; p < e;) {
        // a run of pages in the same committed state
        const bool c = info_[p] & COMMITTED;
        u32 q = p;
        while (q < e && bool(info_[q] & COMMITTED) == c) {
            if (info_[q] & P_X) was_exec = true;
            q++;
        }
        u8* h = base_ + u64(p) * PAGE;
        const SIZE_T n = SIZE_T(q - p) * PAGE;
        if (c) {
            DWORD old;
            if (!VirtualProtect(h, n, host_prot(prot), &old)) {
                if (info_[p] & SHARED) return -L_EACCES;  // e.g. PROT_WRITE on a read-only view
                fatal("VirtualProtect failed (%lu)", GetLastError());
            }
        } else if (prot) {
            if (!VirtualAlloc(h, n, MEM_COMMIT, host_prot(prot))) fatal("commit failed (%lu)", GetLastError());
        }
        for (u32 i = p; i < q; i++) info_[i] = u8((info_[i] & SHARED) | MAPPED | ((c || prot) ? COMMITTED : 0) | (prot & 7));
        p = q;
    }
    if (was_exec && on_invalidate) on_invalidate(addr, len);
    return 0;
}

void Memory::zero(u32 addr, u32 len) {
    std::lock_guard lk(mu);
    len = page_up(len);
    note(addr, len, 'z');
    for (u32 p = addr / PAGE, e = p + len / PAGE; p < e; p++) {
        if (!(info_[p] & COMMITTED) || (info_[p] & SHARED)) continue;  // a shared page keeps the file's data
        u8* h = base_ + u64(p) * PAGE;
        // writable: clear in place, so that the page never becomes inaccessible
        // for the other threads (glibc's cached thread stacks are madvised and
        // reused by the next thread)
        if (info_[p] & P_W) { memset(h, 0, PAGE); continue; }
        DWORD old;
        if (!VirtualProtect(h, PAGE, PAGE_READWRITE, &old)) fatal("zero %08x: VirtualProtect failed (%lu)", p * PAGE, GetLastError());
        memset(h, 0, PAGE);
        VirtualProtect(h, PAGE, host_prot(info_[p] & 7), &old);
    }
}

u32 Memory::brk(u32 newbrk) {
    std::lock_guard lk(mu);
    if (newbrk < brk_base_) return brk_cur_;
    const u32 cur_top = page_up(brk_cur_), new_top = page_up(newbrk);
    if (new_top > cur_top) {
        if (in_pool(cur_top, new_top - cur_top)) return brk_cur_;
        for (u32 p = cur_top / PAGE; p < new_top / PAGE; p++)
            if (info_[p] & MAPPED) return brk_cur_;
        set_pages(cur_top, new_top - cur_top, P_R | P_W);
    } else if (new_top < cur_top) {
        unmap(new_top, cur_top - new_top);
    }
    brk_cur_ = newbrk;
    return brk_cur_;
}

bool Memory::check(u32 addr, u32 len, int need) const {
    if (len == 0) return true;
    if (u64(addr) + len > SPACE) return false;
    for (u32 p = addr / PAGE, e = u32((u64(addr) + len - 1) / PAGE); p <= e; p++) {
        const u8 v = info_[p];
        if (!(v & COMMITTED)) return false;
        if ((need & P_W) && !(v & P_W)) return false;
        if ((need & (P_R | P_X)) && !(v & (P_R | P_X | P_W))) return false;
    }
    return true;
}

bool Memory::copy_in(void* dst, u32 g, u32 len) const {
    if (!check(g, len, P_R)) return false;
    memcpy(dst, base_ + g, len);
    return true;
}

bool Memory::copy_out(u32 g, const void* src, u32 len) {
    if (!check(g, len, P_W)) return false;
    memcpy(base_ + g, src, len);
    return true;
}

bool Memory::read_cstr(u32 g, std::string& out, size_t max) const {
    out.clear();
    while (out.size() < max) {
        if (!check(g, 1, P_R)) return false;
        const u32 room = PAGE - (g & (PAGE - 1));
        const char* s = reinterpret_cast<const char*>(base_ + g);
        const size_t n = strnlen(s, room);
        out.append(s, n);
        if (n < room) return true;
        g += room;
    }
    return false;
}
}  // namespace unspike
