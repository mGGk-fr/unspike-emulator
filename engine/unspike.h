// unspike.h - shared declarations of the user-mode armhf Linux runner.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace unspike {
using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s32 = int32_t;
using s64 = int64_t;

// Linux errno values (asm-generic, same on ARM)
enum {
    L_EPERM = 1, L_ENOENT = 2, L_ESRCH = 3, L_EINTR = 4, L_EIO = 5, L_ENXIO = 6, L_E2BIG = 7,
    L_EBADF = 9, L_ECHILD = 10, L_EAGAIN = 11, L_ENOMEM = 12, L_EACCES = 13, L_EFAULT = 14,
    L_EBUSY = 16, L_EEXIST = 17, L_EXDEV = 18, L_ENODEV = 19, L_ENOTDIR = 20, L_EISDIR = 21,
    L_EINVAL = 22, L_ENFILE = 23, L_EMFILE = 24, L_ENOTTY = 25, L_EFBIG = 27, L_ENOSPC = 28,
    L_ESPIPE = 29, L_EROFS = 30, L_EPIPE = 32, L_ERANGE = 34, L_ENAMETOOLONG = 36,
    L_ENOSYS = 38, L_ENOTEMPTY = 39, L_ELOOP = 40, L_ENOTSOCK = 88, L_EPROTONOSUPPORT = 93,
    L_EOPNOTSUPP = 95, L_EAFNOSUPPORT = 97, L_EADDRNOTAVAIL = 99, L_ENETUNREACH = 101,
    L_ECONNREFUSED = 111, L_ETIMEDOUT = 110,
};

// ---------------------------------------------------------------- util.cpp
extern int g_verbose;  // 0 quiet, 1 unimplemented things, 2 + syscall trace
void logf(const char* fmt, ...);
[[noreturn]] void fatal(const char* fmt, ...);
u64 mono_ns();       // monotonic clock, ns
u64 realtime_ns();   // since the Unix epoch, ns
void sleep_ns(u64 ns);  // high-resolution sleep
std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& s);

// -------------------------------------------------------------- memory.cpp
constexpr u32 PAGE = 4096;
enum { P_R = 1, P_W = 2, P_X = 4 };

// The whole 32-bit guest address space is one 4 GiB host range: guest address
// g lives at base()+g, which is what dynarmic's fastmem expects. Around a pool
// of placeholders [POOL_LO, POOL_HI), where MAP_SHARED mappings of host files
// become real file views (coherent with the other threads and with the other
// processes mapping the same file: the renderer, the launcher's switch and lamp
// panels), private pages are committed / protected at 4 KiB granularity.
// Below the pool, the space is a grid of PIECE-sized reservations: a run of
// unused ones can be turned back into placeholders and replaced by views of the
// card image (map_image), which a single reservation would not allow.
class File;
struct ImageRun { u64 file_off, len, img_off; };  // a file's bytes [file_off, +len) at img_off in the card image
class Memory {
public:
    bool init();
    u8* base() const { return base_; }
    u8* ptr(u32 g) const { return base_ + g; }
    // map: returns the guest address, or a negative errno
    s64 map(u32 addr, u32 len, int prot, bool fixed);
    int unmap(u32 addr, u32 len);
    int protect(u32 addr, u32 len, int prot);
    u32 brk(u32 newbrk);
    void set_brk_base(u32 b) { brk_base_ = brk_cur_ = b; }
    bool check(u32 addr, u32 len, int need) const;
    int page_prot(u32 addr) const { return info_[addr >> 12] & 7; }
    bool mapped(u32 addr) const { return info_[addr >> 12] & MAPPED; }
    bool read_cstr(u32 g, std::string& out, size_t max = 4096) const;
    bool copy_in(void* dst, u32 g, u32 len) const;
    bool copy_out(u32 g, const void* src, u32 len);
    template <class T> bool get(u32 g, T& v) const { return copy_in(&v, g, sizeof(T)); }
    template <class T> bool put(u32 g, const T& v) { return copy_out(g, &v, sizeof(T)); }
    void zero(u32 addr, u32 len);  // MADV_DONTNEED on private anonymous memory
    // a view of a host file in the pool; returns the guest address or a negative
    // errno (-L_ENODEV: not possible here, use a private copy instead)
    s64 map_shared(u32 len, int prot, void* file, u64 off);
    // a read-only mapping of a file of the card image: views of the image where
    // its extents allow, then private pages for the rest ([viewed, len): the
    // caller fills them and sets their protection). Returns the guest address,
    // -L_ENODEV (not possible: copy instead) or -L_ENOMEM.
    s64 map_image(u32 len, File& f, u64 off, u32& viewed);
    bool shared(u32 addr) const { return info_[addr >> 12] & SHARED; }
    std::recursive_mutex mu;
    std::function<void(u32, u32)> on_invalidate;  // guest code range changed
    static constexpr u32 MMAP_TOP = 0xb6f00000;  // top-down mmap area ends here
    static constexpr u32 STACK_TOP = 0xbf000000;
    static constexpr u32 POOL_LO = 0xc0000000, POOL_HI = 0xe0000000;  // shared views, above the 3 GiB of a Linux user space
    static constexpr u32 MMAP_FLOOR = 0x10000000;  // private top-down mmaps stop here
    static constexpr u32 PIECE = 16u << 20;          // the grid of reservations below the pool
private:
    enum : u8 { MAPPED = 0x80, COMMITTED = 0x40, SHARED = 0x20 };
    struct View { u32 len; };
    std::map<u32, View> views_;  // guest address -> file view (the pool's and the image's)
    struct Piece { u32 len; bool view; };
    std::map<u32, Piece> pieces_;  // [0, POOL_LO) as host allocations: reservations and image views
    void unmap_view(u32 addr);
    u64 alloc_end(u32 a) const;  // where the host allocation holding a ends (Virtual* calls stop there)
    bool unused(u32 addr, u32 len) const;
    void reserve_span(u32 lo, u32 hi);  // one placeholder -> reservations on the grid
    void release_pieces(u32 lo, u32 hi);  // whole unused reservations -> one placeholder
    void regrid(u32 addr, u32 len);
    static bool in_pool(u32 addr, u32 len) { return addr < POOL_HI && u64(addr) + len > POOL_LO; }
    void set_pages(u32 addr, u32 len, int prot);
    u32 find_free(u32 len) const;
    u8* base_ = nullptr;
    std::vector<u8> info_;
    u32 brk_base_ = 0, brk_cur_ = 0;
};

// ----------------------------------------------------------------- vfs.cpp
struct Stat {
    u64 dev = 1, ino = 0;
    u32 mode = 0, nlink = 1, uid = 0, gid = 0;
    u64 rdev = 0;
    s64 size = 0;
    u32 blksize = 4096;
    u64 blocks = 0;
    s64 atime = 0, mtime = 0, ctime = 0;
};
constexpr u32 S_IFMT_ = 0170000, S_IFDIR_ = 0040000, S_IFREG_ = 0100000, S_IFLNK_ = 0120000,
              S_IFCHR_ = 0020000, S_IFIFO_ = 0010000, S_IFSOCK_ = 0140000;

class Process;
class File {
public:
    virtual ~File() = default;
    virtual void* host_handle() { return nullptr; }  // a Win32 file handle, for coherent MAP_SHARED
    // where [off, off+len) lies in the card image, as long as it is in place
    // there (runs in order, stopping at a hole); returns the image's section
    // handle, or nullptr if the file is not in a card image
    virtual void* image_runs(u64 /*off*/, u64 /*len*/, std::vector<ImageRun>& /*out*/) { return nullptr; }
    virtual s64 read(void*, u32) { return -L_EINVAL; }
    virtual s64 write(const void*, u32) { return -L_EINVAL; }
    virtual s64 pread(void*, u32, s64) { return -L_ESPIPE; }
    virtual s64 pwrite(const void*, u32, s64) { return -L_ESPIPE; }
    virtual s64 lseek(s64, int) { return -L_ESPIPE; }
    virtual int fstat(Stat& st) = 0;
    virtual s64 getdents64(u8*, u32) { return -L_ENOTDIR; }
    virtual int ioctl(Process&, u32 /*req*/, u32 /*arg*/) { return -L_ENOTTY; }
    virtual int truncate(s64) { return -L_EINVAL; }
    virtual int sync() { return 0; }  // fsync / fdatasync: a host file flushes to disk
    // poll(2) readiness, as POLLIN 1 | POLLOUT 4 | POLLERR 8 | POLLHUP 16: a plain
    // file is always ready; pipes and eventfds say when they are
    virtual int poll_events() { return 1 | 4; }
    std::string path;
    int flags = 0;  // open flags (status part)
};
using FilePtr = std::shared_ptr<File>;

// A read-only file system the guest tree is assembled from (a tar of the
// guest tree, an ext4 partition of the card read in place).
struct LNode {
    char type = '0';  // '0' file, '2' symlink, '5' directory
    u32 mode = 0644, uid = 0, gid = 0;
    s64 mtime = 0;
    u64 size = 0;
    std::string link;
    u64 ino = 0;
};
class LowerFs {
public:
    virtual ~LowerFs() = default;
    // rel is "/" or "/a/b", relative to the file system's root; no symlink following
    virtual bool lookup(const std::string& rel, LNode& n) = 0;
    virtual void list(const std::string& rel, std::vector<std::pair<std::string, char>>& out) = 0;
    virtual FilePtr open(const std::string& rel, const LNode& n) = 0;
};
std::unique_ptr<LowerFs> open_tar_fs(const std::string& host_path);
// partition: 1-based MBR partition number; subdir: the directory of it to expose
std::unique_ptr<LowerFs> open_ext4_fs(const std::string& card_path, int partition, const std::string& subdir);
std::unique_ptr<LowerFs> open_fat_fs(const std::string& card_path, int partition);  // FAT12/16, read whole
std::unique_ptr<LowerFs> open_host_dir_fs(const std::wstring& host_dir);           // read-only host directory

// The guest root: read-only lower file systems mounted at guest paths, under
// a writable upper layer (a host directory). Writes copy a file up; deletions
// of lower entries are whiteouts. Symlinks exist only in the lower layers.
// /dev, /proc and /sys are synthesised.
class Vfs {
public:
    Vfs();
    ~Vfs();
    void mount(const std::string& guest_prefix, std::unique_ptr<LowerFs> fs);
    void set_upper(const std::wstring& host_dir);
    void set_volatile(const std::wstring& host_dir, std::vector<std::string> prefixes);
    void add_null_device(const std::string& path) { null_devs_.push_back(path); }
    // devices of our own under /dev: opening one calls its function (audio.cpp)
    std::map<std::string, std::function<FilePtr()>> dev_hooks;
    // contents of a synthesised /proc or /sys file ("" + false = absent)
    std::function<bool(const std::string& canon, std::string& out)> proc_gen;
    // what is written to one (a thread's name into /proc/self/task/<tid>/comm)
    std::function<void(const std::string& canon, const std::string& data)> proc_write;
    int open(const std::string& abs, int flags, u32 mode, FilePtr& out);
    int stat(const std::string& abs, Stat& st, bool follow);
    int readlink(const std::string& abs, std::string& out);
    int mkdir(const std::string& abs, u32 mode);
    int unlink(const std::string& abs, bool dir);
    int rename(const std::string& from, const std::string& to);
    // canonical absolute path with every symlink resolved (the last one only if follow)
    int resolve(const std::string& abs, std::string& out, bool follow);
    std::string exe_path;  // what /proc/self/exe points to
    struct Entry;
    std::wstring upper_path(const std::string& canon) const;
private:
    Entry lookup(const std::string& canon) const;
    bool ensure_upper_parent(const std::string& canon);
    int copy_up(const std::string& canon, const Entry& e, bool contents);
    std::vector<std::pair<std::string, u8>> list_dir(const std::string& canon) const;
    int find_mount(const std::string& canon, std::string& rel) const;
    struct Mount { std::string prefix; std::unique_ptr<LowerFs> fs; };
    std::vector<Mount> mounts_;
    std::vector<std::string> null_devs_;
    std::wstring upper_, vol_;
    std::vector<std::string> vol_prefixes_;
    std::mutex wh_mu_;
    std::unordered_map<std::string, bool> whiteouts_;
};
std::string path_join(const std::string& base, const std::string& rel);
std::string path_normalize(const std::string& p);  // collapse //, ., .. (lexically)

// ----------------------------------------------------------------- cpu.cpp
class Thread;
constexpr size_t MAX_CPUS = 256;
constexpr s64 NORET = INT64_MIN;  // syscall result: leave r0 alone

class Process {
public:
    Process();
    ~Process();
    Memory mem;
    Vfs vfs;
    // file descriptors
    std::mutex fd_mu;
    std::vector<FilePtr> fds;
    std::vector<bool> cloexec;
    int add_fd(FilePtr f, int minfd = 0);
    FilePtr get_fd(int fd);
    int close_fd(int fd);
    std::string cwd = "/";
    std::string abs_path(int dirfd, const std::string& p);  // dirfd may be AT_FDCWD
    // threads
    std::mutex thr_mu;
    std::map<u32, Thread*> threads;
    // threads that ended, kept with their jit (and its compiled code) for the
    // next clone: guarded by thr_mu, as threads is
    std::vector<Thread*> thread_pool;
    std::atomic<u32> next_tid{1000};
    std::atomic<bool> exiting{false};
    std::atomic<int> exit_code{0};
    std::atomic<int> live_threads{0};
    u32 pid = 1000;
    void* monitor = nullptr;  // Dynarmic::ExclusiveMonitor*
    // signals: actions are recorded; delivery is to threads waiting in
    // rt_sigtimedwait (glibc's timer helper), asynchronous handlers are not run
    struct SigAction { u32 handler = 0, flags = 0, restorer = 0; u64 mask = 0; };
    SigAction sigactions[65];
    std::mutex sig_mu;
    bool post_signal(u32 tid, const struct SigInfo& si);  // false: no such thread
    // POSIX timers (timer.cpp)
    struct Timers* timers = nullptr;
    s64 timer_syscall(Thread& t, u32 nr, const u32* a);
    // environment knobs
    std::vector<std::string> env;
    // run the main thread until the guest process exits; returns the exit code
    int run_main(u32 entry, u32 sp);
    Thread* new_thread();
    void invalidate_code(u32 addr, u32 len);
    // the name the game gave a thread (prctl PR_SET_NAME, /proc/self/task/<tid>/comm)
    void set_thread_name(u32 tid, const std::string& name);
    std::string thread_name(u32 tid);
    s64 syscall(Thread& t);
    bool strace = false;
};

struct SigInfo {
    int signo = 0, code = 0;
    s32 a = 0, b = 0;  // _timer: timer id, overrun; _kill: pid, uid
    u32 value = 0;     // sigval
};

class Thread {
public:
    Thread(Process& p, size_t cpu_id);
    ~Thread();
    Process& proc;
    u32 tid = 0;
    u32 tls = 0, tls_rw = 0;
    u32 clear_child_tid = 0, robust_list = 0;
    u64 sigmask = 0;
    std::mutex sig_mu;
    std::condition_variable sig_cv;
    std::deque<SigInfo> pending;
    std::atomic<u64> waiting_set{0};  // signals this thread is blocked in sigtimedwait for
    // wait for one of the signals in set; timeout_ns < 0 = forever
    bool wait_signal(u64 set, s64 timeout_ns, SigInfo& out);
    size_t cpu_id;
    std::atomic<bool> halt_req{false};
    bool exited = false;
    std::string name;      // the game's name for it (guarded by proc.thr_mu)
    void* host = nullptr;  // its host thread (a HANDLE), while it runs
    void describe();       // the host thread's description, "guest <name> [<tid>]" (thr_mu held)
    u32* regs();         // r0..r15
    u32* ext_regs();     // s0..s63 / d0..d31
    u32 cpsr();
    void set_cpsr(u32);
    u32 fpscr();
    void set_fpscr(u32);
    void run();          // run until this thread exits
    void halt();         // stop the jit after the current block
    void start_host_thread();
    void reset_for_reuse();  // a pooled thread, before the next clone takes it
    struct Impl;
    std::unique_ptr<Impl> impl;
};
extern thread_local Thread* t_current;

// -------------------------------------------------------------- loader.cpp
struct LoadInfo {
    u32 entry = 0;        // where to start (interpreter entry if any)
    u32 prog_entry = 0;   // AT_ENTRY
    u32 phdr = 0, phnum = 0, phent = 0;
    u32 interp_base = 0;  // AT_BASE
    u32 brk = 0;
};
int load_program(Process& p, const std::string& path, LoadInfo& li);
u32 build_stack(Process& p, const LoadInfo& li, const std::vector<std::string>& argv,
                const std::vector<std::string>& envp, const std::string& execfn);
void map_vector_page(Process& p);  // kuser helpers at 0xffff0000
}  // namespace unspike
