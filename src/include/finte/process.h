/* Shared user-process layer: address spaces, ELF loading, syscalls and ABI.
 *
 * Architecture backends provide page-table construction, root switching,
 * EL0/ring-3 entry, trap-frame copy and NX/read-only PTE encoding. Everything
 * else lives here so x86_64 and arm64 share one user ABI. */
#ifndef FINTE_PROCESS_H
#define FINTE_PROCESS_H

#include "finte/base.h"
#include "finte/object.h"
#include "finte/disk.h"
#include "finte/abi.h"

/* User virtual layout. 4-5 GiB is the private process window; the kernel's
 * low identity map stays supervisor-only in every process root. x86_64 also
 * maps a private low window starting at 4 MiB for standard ET_EXEC images. */
#define FPROC_LOW_USER_BASE    0x00400000ull
#define FPROC_LOW_USER_LIMIT   0x01000000ull
#define FPROC_COMPAT_USER_LIMIT 0x04000000ull
#define FPROC_USER_BASE        0x100000000ull
#define FPROC_STACK_TOP        0x104000000ull
#define FPROC_COMPAT_STACK_TOP 0xBFFE0000ull
#define FPROC_COMPAT_STACK_BYTES (64u * 4096u)
#define FPROC_INTERP_BASE      0x106000000ull
#define FPROC_SHARED_VA        0x108000000ull
#define FPROC_DEVICE_VA        0x109000000ull
#define FPROC_ARENA_VA         0x10C000000ull
#define FPROC_MMAP_BASE        0x110000000ull
#define FPROC_MMAP_LIMIT       0x13C000000ull
#define FPROC_USER_LIMIT       0x140000000ull
#define FPROC_ARENA_MAX_PAGES  4
/* Linux-personality brk window, between the loaded image and the stack. */
#define FPROC_LINUX_BRK_BASE   0x102000000ull
#define FPROC_LINUX_BRK_LIMIT  FPROC_STACK_LIMIT

#define FPROC_MAX_PAGES        2048
#define FPROC_MAX_FDS          256
#define FPROC_MAX_OFDS         256
#define FPROC_MAX_MAPS         64
#define FPROC_MAX_MAP_PAGES    128
#define FPROC_MAX_PROCS        16
#define FPROC_MAX_SIGNALS      32
#define FPROC_STACK_PAGES      4
#define FPROC_STACK_BYTES      (FPROC_STACK_PAGES * 4096u)
#define FPROC_STACK_MAX_PAGES  64
#define FPROC_STACK_LIMIT      (FPROC_STACK_TOP - FPROC_STACK_MAX_PAGES * 4096u)
#define FPROC_STACK_ASLR_PAGES 4096u /* 16 MiB stack-top randomization */

#define FPROC_PROT_READ        0x1u
#define FPROC_PROT_WRITE       0x2u
#define FPROC_PROT_EXEC        0x4u
#define FPROC_PROT_DEVICE      0x8u

#define FPROC_OPEN_READ        0x1u
#define FPROC_OPEN_WRITE       0x2u
#define FPROC_OPEN_CREATE      0x4u
#define FPROC_OPEN_TRUNC       0x8u

#define FPROC_FD_NONE          0u
#define FPROC_FD_CONSOLE       1u
#define FPROC_FD_INITRD        2u
#define FPROC_FD_FILE          3u
#define FPROC_FD_SOCKET        4u
#define FPROC_FD_PIPE          5u

/* Native syscalls. The existing demo numbers stay stable. */
#define FPROC_SYS_WRITE        1
#define FPROC_SYS_READ         3
#define FPROC_SYS_OPEN         4
#define FPROC_SYS_CLOSE        5
#define FPROC_SYS_LSEEK        6
#define FPROC_SYS_MMAP         7
#define FPROC_SYS_MUNMAP       8
#define FPROC_SYS_FORK         9
#define FPROC_SYS_EXEC         10
#define FPROC_SYS_KILL         11
#define FPROC_SYS_SIGNAL       12
#define FPROC_SYS_SIGRETURN    13
#define FPROC_SYS_WRITE_FD     14
#define FPROC_SYS_SERVICE_REG  15
#define FPROC_SYS_SERVICE_LOOK 16
#define FPROC_SYS_SERVICE_UNREG 17
#define FPROC_SYS_FS_NS_ROOT   250
#define FPROC_SYS_FS_OPEN      251
#define FPROC_SYS_FS_STAT      252
#define FPROC_SYS_FD_FROM_CAP  253
#define FPROC_SYS_FS_RENAME    254
#define FPROC_SYS_FS_UNLINK    255
#define FPROC_SYS_THREAD_GET_TLS 256
#define FPROC_SYS_FS_RESOLVE   257
#define FPROC_SYS_NS_COMPOSE   258
#define FPROC_SYS_FS_BIND      259
#define FPROC_SYS_DEV_COUNT    260
#define FPROC_SYS_DEV_INFO     261
#define FPROC_SYS_DEV_CLAIM    262
#define FPROC_SYS_DEV_MMIO_MAP 263
#define FPROC_SYS_DEV_DMA_ALLOC 264
#define FPROC_SYS_DEV_QUEUE_ALLOC 265
#define FPROC_SYS_DEV_IRQ_BIND 266
#define FPROC_SYS_DEV_IRQ_ACK  267
#define FPROC_SYS_DEV_FAULT_INFO 268
#define FPROC_SYS_DEV_RELEASE  269
#define FPROC_SYS_DEV_RESET    270
#define FPROC_SYS_DYNSVC       18
#define FPROC_SYS_MMAP_FILE    19
#define FPROC_SYS_EXEC_ARGS    20
#define FPROC_SYS_PIPE         21
#define FPROC_SYS_SYNC         22
#define FPROC_SYS_MINCORE      27
#define FPROC_SYS_MADVISE      28
#define FPROC_SYS_DUP          32
#define FPROC_SYS_DUP2         33
#define FPROC_SYS_CAP_DROP     34
#define FPROC_SYS_CAP_MASK_TYPE 35
#define FPROC_CAP_TYPE_NAMESPACE 7
#define FPROC_SYS_GETITIMER    36
#define FPROC_SYS_ALARM        37
#define FPROC_SYS_SETITIMER    38
#define FPROC_SYS_GETPID       39
#define FPROC_SYS_WAITPID      40
#define FPROC_WNOHANG          1
#define FPROC_WUNTRACED        2
#define FPROC_WCONTINUED       4
#define FPROC_SYS_EXIT         60
#define FPROC_SYS_FCNTL        72
#define FPROC_SYS_SWAPON       167
#define FPROC_SYS_SWAPOFF      168
#define FPROC_MADV_PAGEOUT     21
#define FPROC_F_DUPFD          0
#define FPROC_F_GETFD          1
#define FPROC_F_SETFD          2
#define FPROC_F_GETFL          3
#define FPROC_F_SETFL          4
#define FPROC_FD_CLOEXEC       0x1
/* Console text-cell and raw key commands on a console descriptor.  Additive
 * fcntl operations for ring-3 games/text UIs; 80x25 cells, packed as
 * `ch | (fg << 8) | (bg << 12)` with ANSI color indices 0..15. */
#define FPROC_F_CONSOLE_BEGIN  100
#define FPROC_F_CONSOLE_BLIT   101
#define FPROC_F_CONSOLE_END    102
#define FPROC_F_CONSOLE_POLL   103
#define FPROC_F_CONSOLE_POLL_EVENT 104
#define FPROC_F_CONSOLE_GFX_INFO   110
#define FPROC_F_CONSOLE_GFX_BEGIN  111
#define FPROC_F_CONSOLE_GFX_BLIT   112
#define FPROC_F_CONSOLE_GFX_END    113
/* GFX_BLIT argument points at a little-endian u32 width, u32 height header
 * followed by width*height RGBA8 pixels (max 256x160). */
#define FPROC_GFX_HEADER_BYTES     8u
#define FPROC_GFX_MAX_WIDTH        256u
#define FPROC_GFX_MAX_HEIGHT       160u
#define FPROC_GFX_MAX_PIXEL_BYTES  (256u * 160u * 4u)
#define FPROC_CONSOLE_COLS     80
#define FPROC_CONSOLE_ROWS     25
#define FPROC_SYS_TIME         200
#define FPROC_SYS_SLEEP        201
#define FPROC_SYS_YIELD        202
#define FPROC_SYS_IPC_SEND     210
#define FPROC_SYS_IPC_RECV     211
#define FPROC_SYS_IPC_SEND_CAP 212
#define FPROC_SYS_IPC_RECV_CAP 213
#define FPROC_SYS_CHAN_CREATE  214
#define FPROC_SYS_IPC_SEND_TAG 215
#define FPROC_SYS_IPC_RECV_TAG 216
#define FPROC_SYS_CHAN_INFO    217
#define FPROC_SYS_CHAN_ENDPOINT_CREATE 218
#define FPROC_SYS_CHAN_CLOSE   219
#define FPROC_ENDPOINT_RIGHTS  (FINTE_R_SEND | FINTE_R_RECV | \
                                FINTE_R_CONTROL | FINTE_R_GRANT)
#define FPROC_SYS_SHM_ADDR     220
#define FPROC_SYS_SERVICE_AUDIT 221
#define FPROC_SYS_ABI_INFO     FINTE_SYS_ABI_INFO
#define FPROC_SYS_FLOW_GROUP_CREATE    223
#define FPROC_SYS_FLOW_GROUP_ADD       224
#define FPROC_SYS_FLOW_GROUP_REMOVE    225
#define FPROC_SYS_FLOW_GROUP_COUNT     226
#define FPROC_SYS_FLOW_GROUP_SUSPEND   227
#define FPROC_SYS_FLOW_GROUP_RESUME    228
#define FPROC_SYS_FLOW_GROUP_TERMINATE 229
#define FPROC_SYS_ARENA_MAP    230
#define FPROC_SYS_THREAD_CREATE      231
#define FPROC_SYS_THREAD_JOIN        232
#define FPROC_SYS_THREAD_EXIT        233
#define FPROC_SYS_FLOW_SELF_CAP      234
#define FPROC_SYS_FLOW_INFO_CAP      235
#define FPROC_SYS_FLOW_SUSPEND_CAP   236
#define FPROC_SYS_FLOW_RESUME_CAP    237
#define FPROC_SYS_FLOW_TERMINATE_CAP 238
#define FPROC_SYS_THREAD_SET_TLS     239

#define FPROC_SIGINT           2
#define FPROC_SIGKILL          9
#define FPROC_SIGUSR1          10
#define FPROC_SIGSEGV          11
#define FPROC_SIGUSR2          12
#define FPROC_SIGALRM          14
#define FPROC_SIGTERM          15
#define FPROC_SIGCHLD          17
#define FPROC_SIGCONT          18
#define FPROC_SIGSTOP          19
#define FPROC_SIGVTALRM        26
#define FPROC_SIGPROF          27
#define FPROC_SYS_SIGPROCMASK  41
#define FPROC_SYS_SETPGID      42
#define FPROC_SYS_GETPGRP      43
#define FPROC_SYS_SOCKET       240
#define FPROC_SYS_CONNECT      241
#define FPROC_SYS_SEND         242
#define FPROC_SYS_RECV         243
#define FPROC_SYS_BIND         244
#define FPROC_SYS_SENDTO       245
#define FPROC_SYS_RECVFROM     246
#define FPROC_SYS_FS_OPEN_CRED 247
#define FPROC_SIG_BLOCK        0
#define FPROC_SIG_UNBLOCK      1
#define FPROC_SIG_SETMASK      2

typedef struct faddr_space faddr_space_t;
typedef struct fproc fproc_t;
typedef struct fproc_arch_ops fproc_arch_ops_t;

typedef struct ffile_desc ffile_desc_t;

/* A descriptor is a reference to a shared open-file description. Dups and
 * fork children share the description and therefore the offset. */
typedef struct ffd {
    ffile_desc_t *ofd;
    uint8_t fd_flags;
} ffd_t;

#define FPROC_MAP_ANON         0
#define FPROC_MAP_FILE         1
#define FPROC_MAP_INITRD       2

typedef struct fmap {
    uint8_t used;
    uint8_t kind;
    uint8_t prot;
    uint8_t pad;
    uint16_t page_count;
    uint16_t pad2;
    uint64_t va;
    uint64_t len;
    fhandle_t file;
    const uint8_t *data;
    uint64_t file_size;
    uint64_t file_off;
    uint64_t swapped[FPROC_MAX_MAP_PAGES]; /* slot + 1, 0 = resident */
} fmap_t;

typedef struct fsig {
    uint64_t handler;
    uint64_t restorer;
    uint64_t mask;
    uint32_t flags;
    uint32_t pending;
} fsig_t;


struct faddr_space {
    uint32_t refs;
    uint32_t asid;
    uint8_t allow_rwx; /* historical a.out compatibility only */
    uint64_t root;
    uint64_t kernel_root;
    uint64_t pages[FPROC_MAX_PAGES];
    uint32_t page_count;
    const fproc_arch_ops_t *ops;
    void *arch;
};

struct fproc {
    uint32_t pid;
    uint32_t pgid;
    uint32_t cpu;
    uint32_t thread_count;
    uint32_t next_tid;
    uint32_t uid;
    uint32_t euid;
    uint32_t suid;
    uint32_t gid;
    uint32_t egid;
    uint32_t sgid;
    faddr_space_t *space; /* weak: the Flow owns the reference */
    uint64_t entry;
    uint64_t entry_sp;    /* Linux initial stack; 0 = native stack top */
    uint64_t stack_top;
    uint64_t stack_low;
    uint64_t stack_limit;
    uint64_t linux_brk_limit;
    uint64_t shared_phys;
    fflow_t *flow;
    fhandle_t flow_handle;
    int ipc_cap;
    int arena_cap;
    int faulted;
    int killed;
    uint32_t exit_code;
    uint32_t term_sig;
    uint8_t expected_fault;
    uint8_t fork_child;
    uint8_t stopped;
    uint8_t stop_pending;
    uint8_t stop_acked;
    uint8_t cont_pending;
    uint8_t abi32; /* x86 compatibility-mode Linux process (a.out) */
    uint8_t orphan;
    uint8_t resources_released;
    uint8_t console_required;
    uint64_t timer_expire_ns;   /* absolute; 0 = disarmed */
    uint64_t timer_interval_ns; /* 0 = one-shot */
    uint64_t vtimer_left_ns;    /* ITIMER_VIRTUAL remaining CPU time */
    uint64_t vtimer_interval_ns;
    uint64_t ptimer_left_ns;    /* ITIMER_PROF remaining CPU time */
    uint64_t ptimer_interval_ns;
    char name[FINTE_NAME_MAX];
    ffd_t *fds;
    uint32_t fd_capacity;
    fmap_t maps[FPROC_MAX_MAPS];
    uint64_t mmap_next;
    uint64_t linux_brk;
    uint64_t linux_brk_end;
    uint64_t linux_end_code;
    uint64_t clear_child_tid;
    uint64_t robust_list;
    fsig_t sigs[FPROC_MAX_SIGNALS];
    void *fork_frame;
    struct fproc *parent;
    struct fproc *children;
    struct fproc *next_sibling;
    struct fproc *next_orphan;
};

struct fproc_arch_ops {
    uint16_t elf_machine;
    const char *name;
    int (*space_create)(faddr_space_t *as);
    void (*space_destroy)(faddr_space_t *as);
    int (*space_clone)(faddr_space_t *dst, faddr_space_t *src);
    int (*map_page)(faddr_space_t *as, uint64_t va, uint64_t pa,
                    uint32_t prot);
    int (*unmap_page)(faddr_space_t *as, uint64_t va, uint64_t *pa);
    uint64_t (*translate)(faddr_space_t *as, uint64_t va, int write);
    uint32_t (*prot)(faddr_space_t *as, uint64_t va);
    uint64_t (*root)(faddr_space_t *as);
    void (*switch_root)(faddr_space_t *as);
    uint64_t (*kernel_root)(void);
    void (*flush_space)(faddr_space_t *as);
    void (*enter_user)(uint64_t entry, uint64_t usp,
                       uint64_t kstack_top) __attribute__((noreturn));
    void (*enter_user_arg)(uint64_t entry, uint64_t arg, uint64_t usp,
                           uint64_t kstack_top) __attribute__((noreturn));
    void (*enter_frame)(void *frame,
                        uint64_t kstack_top) __attribute__((noreturn));
    void (*exec_frame)(void *frame, uint64_t entry, uint64_t sp);
    void (*prepare)(void);
    uint32_t (*frame_size)(void);
    void (*fork_frame)(void *dst, const void *src);
    int (*signal_setup)(faddr_space_t *as, void *frame, uint64_t handler,
                        uint64_t restorer, uint32_t sig);
    int (*signal_setup_linux)(fproc_t *p, fthread_t *t, void *frame,
                              uint64_t handler, uint64_t restorer,
                              uint32_t sig, uint32_t flags, uint64_t mask);
    uint64_t (*signal_restore)(void *frame, const void *saved);
};

/* fproc_arch() is implemented by the selected architecture. */
const fproc_arch_ops_t *fproc_arch(void);

faddr_space_t *finte_as_create(void);
faddr_space_t *finte_as_clone(faddr_space_t *src);
faddr_space_t *finte_as_ref(faddr_space_t *as);
void finte_as_unref(faddr_space_t *as);
void *finte_as_alloc_page(faddr_space_t *as);
void finte_as_free_page(faddr_space_t *as, void *page);
int finte_as_map(faddr_space_t *as, uint64_t va, uint64_t pa, uint32_t prot);
int finte_as_unmap(faddr_space_t *as, uint64_t va, uint64_t *pa);
uint64_t finte_as_translate(faddr_space_t *as, uint64_t va, int write);
uint32_t finte_as_prot(faddr_space_t *as, uint64_t va);
int finte_as_user_ok(faddr_space_t *as, uint64_t va, uint64_t len, int write);
uint64_t finte_as_root(faddr_space_t *as);
void finte_as_switch(faddr_space_t *as);
void finte_as_switch_kernel(void);
void finte_as_flush(faddr_space_t *as);
uint32_t finte_as_live_spaces(void);
int finte_as_has_page(faddr_space_t *as, uint64_t pa);
int finte_as_share_page(faddr_space_t *as, uint64_t pa);
int finte_as_forget_page(faddr_space_t *as, uint64_t pa);
uint32_t finte_cow_prot(uint64_t pa);
int finte_cow_share(uint64_t pa, uint32_t prot);
int finte_cow_put(uint64_t pa);
int finte_as_cow_fault(faddr_space_t *as, uint64_t va, int write);

fproc_t *finte_proc_create(const char *name, const char *elf, uint32_t pid,
                           uint64_t shared_phys, fhandle_t chan,
                           uint32_t chan_rights, fhandle_t arena,
                           uint32_t arena_page, uint32_t arena_rights);
int finte_proc_start(fproc_t *p);
void finte_proc_destroy(fproc_t *p);
fproc_t *finte_proc_find(uint32_t pid);
int finte_proc_waitpid(fproc_t *p, int32_t pid, uint64_t status_uva,
                       int options, int linux_status);
uint64_t finte_proc_syscall(fproc_t *p, uint64_t nr, uint64_t a0,
                            uint64_t a1, uint64_t a2, uint64_t a3,
                            uint64_t a4, uint64_t a5, void *frame);
/* Linux-x86_64 personality entered through the syscall instruction. */
uint64_t finte_linux_proc_syscall(fproc_t *p, uint64_t nr,
                                  const uint64_t args[6], void *frame);
/* Linux 1.0-era i386 a.out personality entered through compat int 0x80.
 * Returns >= 0 or -errno in the 32-bit Linux convention. */
int64_t finte_linux32_proc_syscall(fproc_t *p, uint32_t nr,
                                   const uint32_t args[6], void *frame);
int finte_proc_linux32_uselib(fproc_t *p, const char *path);
uint64_t finte_proc_linux_clone(fproc_t *p, const uint64_t *parent_frame,
                                uint64_t flags, uint64_t child_stack,
                                uint64_t parent_tid, uint64_t child_tid,
                                uint64_t tls);
/* Wake all Linux futex waiters of p blocked on uaddr (used by
 * CLONE_CHILD_CLEARTID); implemented by the x86_64 compatibility module with
 * a no-op stub on other architectures. */
void finte_linux_futex_wake_addr(fproc_t *p, uint64_t uaddr);
/* Remove any futex waiters owned by a released Thread so dead/reused Thread
 * slots can never be woken through stale waiter records. */
void finte_linux_futex_reap_thread(fthread_t *t);
uint64_t finte_proc_linux_fork(fproc_t *p, const uint64_t *parent_frame);
int finte_proc_kill(fproc_t *p, int32_t pid, uint32_t sig);
int finte_proc_tkill(fproc_t *p, uint32_t tid, uint32_t sig);
uint64_t finte_proc_linux_exec(fproc_t *p, uint64_t path_uva,
                               uint64_t argv_uva, uint64_t envp_uva,
                               void *frame);
int finte_proc_fd_valid(fproc_t *p, uint64_t fd);
int finte_proc_fd_read(fproc_t *p, uint64_t fd, uint64_t uva, uint64_t len);
int finte_proc_fd_write(fproc_t *p, uint64_t fd, uint64_t uva, uint64_t len);
int finte_proc_fd_pread(fproc_t *p, int fd, uint64_t offset, uint64_t uva,
                        uint64_t len);
int finte_proc_fd_pwrite(fproc_t *p, int fd, uint64_t offset, uint64_t uva,
                         uint64_t len);

/* Socket helpers shared by the native and Linux personalities. They return
 * 0 or a positive byte count on success and a negative FINTE_ERR_* code on
 * failure. Addresses are user pointers to sockaddr_in. */
int finte_proc_socket(fproc_t *p, int domain, int type, int protocol);
int finte_proc_socket_connect(fproc_t *p, int fd, uint64_t addr_uva,
                              uint64_t addrlen);
int finte_proc_socket_bind(fproc_t *p, int fd, uint64_t addr_uva,
                           uint64_t addrlen);
int finte_proc_socket_listen(fproc_t *p, int fd, int backlog);
int finte_proc_socket_accept(fproc_t *p, int fd, uint64_t addr_uva,
                             uint64_t addrlen_uva, int flags);
int finte_proc_socket_sendto(fproc_t *p, int fd, uint64_t buf_uva,
                             uint64_t len, uint64_t flags,
                             uint64_t addr_uva, uint64_t addrlen);
int finte_proc_socket_recvfrom(fproc_t *p, int fd, uint64_t buf_uva,
                               uint64_t len, uint64_t flags,
                               uint64_t addr_uva, uint64_t addrlen_uva);
int finte_proc_socket_recvmsg(fproc_t *p, int fd, uint64_t msg_uva,
                              uint64_t flags);
int finte_proc_socket_readable(fproc_t *p, int fd);
int finte_proc_socket_nonblock(fproc_t *p, int fd);
uint64_t finte_proc_mmap_anon(fproc_t *p, uint64_t addr, uint64_t len,
                              uint64_t prot);
uint64_t finte_proc_mmap_file_at(fproc_t *p, uint64_t fd, uint64_t len,
                                 uint64_t prot, uint64_t offset, uint64_t addr,
                                 int fixed);
int finte_proc_munmap(fproc_t *p, uint64_t addr, uint64_t len);
int finte_proc_fd_open(fproc_t *p, const char *path, uint32_t flags);
int finte_proc_fd_close(fproc_t *p, int fd);
int finte_proc_fd_dup(fproc_t *p, int oldfd);
int finte_proc_fd_dup2(fproc_t *p, int oldfd, int newfd);
int finte_proc_fd_fcntl(fproc_t *p, int fd, int cmd, long arg);
int finte_proc_fd_pipe(fproc_t *p, int fds[2]);
int finte_proc_fd_readable(fproc_t *p, int fd);
int finte_proc_fd_writable(fproc_t *p, int fd);
int finte_proc_fd_is_pipe(fproc_t *p, int fd);
void finte_proc_pipe_remove_thread(fthread_t *t);
int64_t finte_proc_fd_seek(fproc_t *p, int fd, int64_t off, int whence);
int finte_proc_fd_size(fproc_t *p, int fd, uint64_t *size);
int finte_proc_fd_stat(fproc_t *p, int fd, fdfs_stat_t *out);
int finte_proc_path_stat(fproc_t *p, const char *path, fdfs_stat_t *out);
int finte_user_copy_in(fflow_t *f, void *dst, uint64_t uva, size_t len);
int finte_user_copy_out(fflow_t *f, uint64_t uva, const void *src, size_t len);
int finte_user_range_ok(fflow_t *f, uint64_t uva, uint64_t len, int write);
void finte_user_fault(uint64_t vec, uint64_t rip, uint64_t cr2);
int finte_proc_page_fault(fproc_t *p, uint64_t va, int write);
void finte_process_signal_check(fproc_t *p, void *frame);
fthread_t *finte_proc_current_thread(fflow_t *f);
int finte_proc_signal_pending(const fproc_t *p);
void finte_proc_timer_tick(void);
void finte_proc_cpu_tick(uint64_t ns, int user);
/* Explicit startup authorization roles. Ordinary native apps receive only a
 * read-only root namespace; interactive shells get write access; admin/test
 * launchers can request control authority (swap, etc.); the Linux runtime
 * policy is explicit and separate from native app policy. */
typedef enum {
    FPROC_ROLE_APP = 0,
    FPROC_ROLE_SHELL = 1,
    FPROC_ROLE_ADMIN = 2,
    FPROC_ROLE_LINUX = 3,
    FPROC_ROLE_INIT = 4
} fproc_role_t;

int finte_usermode_run_role(const char *name, uint32_t uid, uint32_t gid,
                            int role, int argc, char *const argv[]);
/* Boot a native user-space init/supervisor with minimal bootstrap caps:
 * read-only root namespace + write-only console. It is an ordinary ring-3
 * process; services it spawns get only the bundles init explicitly passes. */
int finte_usermode_run_init(const char *name, int argc, char *const argv[]);
int finte_usermode_run(const char *name);
int finte_usermode_run_args(const char *name, int argc, char *const argv[]);
int finte_usermode_linux_run(const char *name);
int finte_usermode_linux_run_args_as(const char *name, uint32_t uid,
                                     uint32_t gid, int argc,
                                     char *const argv[]);
int finte_usermode_run_as(const char *name, uint32_t uid, uint32_t gid);
int finte_usermode_run_args_as(const char *name, uint32_t uid, uint32_t gid,
                               int argc, char *const argv[]);
int finte_usermode_linux_run_as(const char *name, uint32_t uid,
                                uint32_t gid);
int finte_proc_demo(void);
int finte_proc_abi_test(void);
int finte_proc_churn(uint32_t count);
void finte_proc_abort(fproc_t *p);
void finte_proc_on_exit(fproc_t *p);
void finte_proc_reap_orphans(void);
void finte_proc_fd_notify_rename(const char *from, const char *to);
void finte_proc_fd_notify_unlink(const char *path);

#endif /* FINTE_PROCESS_H */
