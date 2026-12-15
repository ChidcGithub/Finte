/* Nodes, capabilities, flows, channels, arenas and the core registry. */
#ifndef FINTE_OBJECT_H
#define FINTE_OBJECT_H

#include "finte/base.h"
#include "finte/hal.h"
#include "finte/disk.h"

typedef struct fflow fflow_t;
typedef struct fthread fthread_t;
struct faddr_space;
typedef struct fchan fchan_t;
typedef struct farena farena_t;
typedef struct ffile ffile_t;
typedef struct fdir fdir_t;
typedef struct fnamespace fnamespace_t;

typedef struct fnode {
    uint16_t type;
    uint16_t flags;
    uint32_t gen;
    uint32_t refs;
    uint32_t index;
    uint32_t aux;
    uint32_t epoch; /* revocation epoch for live capabilities */
    uint32_t reserved;
} fnode_t;

typedef struct fcap {
    fhandle_t handle;
    uint32_t rights;
    uint32_t flags;
    uint64_t offset;
    uint64_t length;
    uint32_t epoch;
    uint32_t reserved;
} fcap_t;

#define FINTE_CAP_SCOPED 0x01u

typedef enum {
    FINTE_FLOW_FREE = 0,
    FINTE_FLOW_READY = 1,
    FINTE_FLOW_RUNNING = 2,
    FINTE_FLOW_BLOCKED = 3,
    FINTE_FLOW_SLEEPING = 4,
    FINTE_FLOW_THROTTLED = 5,
    FINTE_FLOW_DEAD = 6,
    FINTE_FLOW_CREATED = 7,
    FINTE_FLOW_SUSPENDED = 8,
    FINTE_FLOW_TERMINATING = 9
} fflow_state_t;

typedef enum {
    FINTE_FLOW_MODE_SERIAL = 0,
    FINTE_FLOW_MODE_PARALLEL = 1
} fflow_mode_t;

typedef enum {
    FINTE_THREAD_FREE = FINTE_FLOW_FREE,
    FINTE_THREAD_READY = FINTE_FLOW_READY,
    FINTE_THREAD_RUNNING = FINTE_FLOW_RUNNING,
    FINTE_THREAD_BLOCKED = FINTE_FLOW_BLOCKED,
    FINTE_THREAD_SLEEPING = FINTE_FLOW_SLEEPING,
    FINTE_THREAD_THROTTLED = FINTE_FLOW_THROTTLED,
    FINTE_THREAD_DEAD = FINTE_FLOW_DEAD,
    FINTE_THREAD_CREATED = FINTE_FLOW_CREATED,
    FINTE_THREAD_SUSPENDED = FINTE_FLOW_SUSPENDED,
    FINTE_THREAD_TERMINATING = FINTE_FLOW_TERMINATING
} fthread_state_t;

#define FINTE_MAX_FLOW_THREADS 8
#define FINTE_MAX_FLOW_GROUPS 16
#define FINTE_FLOW_GROUP_MEMBERS 16
/* Largest architecture trap frame saved across a signal handler (arm64 is
 * 288 bytes; x86_64 is 160). */
#define FINTE_THREAD_SIG_FRAME_BYTES 288u
typedef struct fflow_group fflow_group_t;
typedef void (*fthread_entry_t)(fflow_t *flow, void *arg);
/* Optional pre-start initializer for core-internal Thread kinds (for example
 * Linux clone threads). Runs under the core lock after capability/FS-binding
 * inheritance and before the Thread context is created or enqueued. */
typedef void (*fthread_init_t)(fthread_t *dst, const fthread_t *creator,
                               void *arg);

typedef enum {
    FINTE_PERSONA_NATIVE = 0,
    FINTE_PERSONA_LINUX = 1
} fpersona_t;

typedef struct fprogram {
    const char *name;
    void (*entry)(fflow_t *flow);
    uint32_t default_fuel;
} fprogram_t;

typedef struct flinux_state {
    int32_t fd_cap[FINTE_MAX_CAPS];
    uint64_t fd_pos[FINTE_MAX_CAPS];
    uint64_t brk;
    uint64_t brk_end;
    uint64_t heap_base;
    int32_t console_cap;
    int32_t dir_cap;
    int32_t arena_cap;
    int32_t last_errno;
} flinux_state_t;

/* A Thread is the CPU execution entity. In the serial-only stage each Flow
 * owns exactly one Thread. The Flow keeps task state and the Thread keeps the
 * context, stack, CPU affinity and scheduler links. */
struct fthread {
    uint8_t in_use;
    uint8_t state;
    uint8_t queued;
    uint8_t blocking;
    uint8_t wake_pending;
    uint8_t wait_send;
    uint8_t suspended_ready;
    uint8_t started;
    uint8_t serial_queued;
    uint8_t reserved0;
    uint16_t slot;
    uint32_t id;
    uint32_t cpu;
    uint32_t priority;
    uint32_t quantum;
    uint64_t cycles;
    uint64_t wake_ns;
    uint64_t linux_tid;
    uint64_t clear_child_tid;
    uint64_t initial_fs_base;
    uint64_t linux_frame[20];
    uint8_t linux_frame_valid;
    /* Private per-Thread capability table (copied from the creator Thread at
     * creation) plus immutable restriction metadata: bit i of cap_slots
     * permits local slot i and cap_rights is the rights ceiling applied to
     * every check and derived install. */
    fcap_t caps[FINTE_MAX_CAPS];
    uint16_t cap_count;
    uint32_t cap_slots;
    uint32_t cap_rights;
    /* Per-Thread FS-service binding endpoints (capability indices in this
     * Thread's table). Inherited by Thread/fork copies and exec-preserved. */
    int16_t fs_req_cap;
    int16_t fs_rep_cap;
    uint8_t fs_bound;
    uint8_t fs_reserved[3];
    /* Per-Thread signal state: blocked/saved masks, alternate stack and the
     * saved trap frame restored by SIGRETURN. Handlers/dispositions and
     * pending signals remain Flow/process-wide in fproc_t. */
    uint32_t sig_blocked;
    uint32_t sig_saved_mask;
    uint64_t altstack_sp;
    uint64_t altstack_size;
    uint32_t altstack_flags;
    uint8_t altstack_active;
    uint8_t sig_frame_valid;
    uint8_t sig_reserved[2];
    uint64_t sig_ret;
    void *sig_frame; /* lazily allocated 4 KiB page while handler active */
    fflow_t *flow;
    fflow_t *wait_flow;
    fchan_t *wait_chan;
    fthread_entry_t entry;
    void *arg;
    uint64_t user_entry;
    uint64_t user_arg;
    uint64_t user_stack;
    struct fthread *next_run;
    struct fthread *next_throttle;
    struct fthread *next_sleep;
    struct fthread *wait_next;
    struct fthread *pipe_next;
    struct fthread *serial_next;
    struct faddr_space *release_space;
    fhal_ctx_t *ctx;
};

struct fflow {
    uint8_t in_use;
    uint8_t state;
    uint8_t persona;
    uint8_t started;
    uint8_t abort;
    uint8_t mode;
    uint8_t suspended;
    uint8_t terminating;
    uint16_t slot;
    uint32_t fuel;
    uint32_t fuel_max;
    uint32_t exit_code;
    int32_t terminate_code;
    fhandle_t self;
    const fprogram_t *prog;
    fthread_t *thread;
    fthread_t *threads[FINTE_MAX_FLOW_THREADS];
    uint32_t thread_count;
    uint32_t running_threads;
    uint32_t live_threads;
    uint32_t next_thread_id;
    uint8_t thread_started_mask;
    uint8_t thread_done_mask;
    uint8_t reserved1[2];
    int32_t thread_exit_code[FINTE_MAX_FLOW_THREADS];
    fthread_t *serial_scheduled;
    fthread_t *serial_head;
    fthread_t *serial_tail;
    struct fthread *waiters;
    fflow_stats_t stats;
    flinux_state_t linux;
    void *user;
    struct faddr_space *space;
    char name[FINTE_NAME_MAX];
};

struct fflow_group {
    uint8_t in_use;
    uint8_t reserved[3];
    fhandle_t self;
    char name[FINTE_NAME_MAX];
    fhandle_t members[FINTE_FLOW_GROUP_MEMBERS];
    uint32_t member_count;
};

struct fchan {
    uint8_t in_use;
    uint8_t closed;
    uint16_t capacity;
    uint16_t head;
    uint16_t tail;
    uint16_t count;
    uint32_t aux;
    fhandle_t self;
    fthread_t *wait_send;
    fthread_t *wait_recv;
    uint64_t sent;
    uint64_t received;
    fmsg_t ring[FINTE_CHAN_CAP];
    fcap_t qcaps[FINTE_CHAN_CAP][FINTE_MSG_CAPS];
    uint8_t qcap_count[FINTE_CHAN_CAP];
    char name[FINTE_NAME_MAX];
};

typedef struct fblock {
    size_t size;
    struct fblock *next;
    uint32_t free;
    uint32_t magic;
    uint32_t scoped;
    uint32_t pad;
} fblock_t;

#define FINTE_ARENA_BLOCK_HDR ((sizeof(fblock_t) + 15u) & ~(size_t)15u)

struct farena {
    uint8_t in_use;
    uint8_t pad[7];
    uint8_t *base;
    size_t size;
    size_t used;
    fblock_t *free_list;
    fhandle_t self;
    uint64_t allocs;
    uint64_t frees;
    uint64_t live_bytes;
    uint64_t peak_bytes;
    char name[FINTE_NAME_MAX];
};

struct ffile {
    uint8_t in_use;
    uint8_t writable;
    uint8_t backend;      /* 0 = static ramdisk data, 1 = mounted file */
    uint8_t deleted;      /* name was unlinked while open */
    uint32_t rights;
    const uint8_t *data;
    size_t size;
    uint64_t offset;
    char path[FDISK_PATH_MAX];
    char name[FINTE_NAME_MAX];
};

struct fdir {
    uint8_t in_use;
    uint8_t pad[3];
    uint16_t count;
    fhandle_t self;
    char name[FINTE_NAME_MAX];
    struct {
        char name[FINTE_NAME_MAX];
        fhandle_t file;
    } ents[FINTE_DIR_ENTS];
};

/* A Namespace is a resource-bound path view. A simple namespace maps virtual
 * "/" to root. A composed namespace adds an optional mount table mapping
 * canonical virtual mount points onto real backend roots with per-mount
 * rights ceilings. */
typedef struct fnamespace_mount {
    char vpath[FDISK_PATH_MAX];
    char root[FDISK_PATH_MAX];
    uint32_t rights;
    uint32_t reserved;
} fnamespace_mount_t;

struct fnamespace {
    uint8_t in_use;
    uint8_t reserved[3];
    fhandle_t self;
    char name[FINTE_NAME_MAX];
    char root[FDISK_PATH_MAX];
    uint32_t mount_count;
    fnamespace_mount_t *mounts;
};

#define FINTE_MAX_NAMESPACES 16
#define FINTE_MAX_DEVICES 16
#define FINTE_DEVICE_NAME_MAX 24
#define FINTE_MAX_ENDPOINTS 64

typedef struct fendpoint {
    uint8_t in_use;
    uint8_t closed;       /* local endpoint closed */
    uint8_t peer_closed;  /* peer explicitly closed */
    uint8_t peer_dead;    /* peer dropped/released without close */
    fhandle_t channel;    /* underlying channel (endpoint holds one ref) */
    fhandle_t peer;       /* non-owning peer endpoint handle */
    fhandle_t self;
} fendpoint_t;

typedef enum {
    FINTE_DEVICE_FREE = 0,
    FINTE_DEVICE_DISCOVERED = 1,
    FINTE_DEVICE_CLAIMED = 2,
    FINTE_DEVICE_RUNNING = 3,
    FINTE_DEVICE_STOPPED = 4,
    FINTE_DEVICE_FAULTED = 5
} fdevice_state_t;

typedef struct fdevice {
    uint8_t in_use;
    uint8_t state;
    uint8_t bus;
    uint8_t dev;
    uint8_t fn;
    uint8_t mmio_mapped;
    uint8_t irq_bound;
    uint8_t reserved;
    uint16_t id;
    uint32_t vendor;
    uint32_t device;
    uint32_t irq;
    uint32_t irq_ack_count;
    uint32_t dma_max_pages;
    uint32_t owner_pid;
    uint32_t rights;
    uint64_t mmio_base;
    uint64_t mmio_size;
    uint64_t dma_phys;
    uint32_t dma_pages;
    uint32_t queue_pages;
    uint64_t queue_phys;
    fhandle_t self;
    char name[FINTE_DEVICE_NAME_MAX];
} fdevice_t;

typedef struct finte_core {
    int initialized;
    int status;
    uint32_t epochs;
    uint32_t rng;
    fnode_t nodes[FINTE_MAX_NODES];
    fflow_t flows[FINTE_MAX_FLOWS];
    fthread_t threads[FINTE_MAX_THREADS];
    fchan_t channels[FINTE_MAX_CHANNELS];
    fendpoint_t endpoints[FINTE_MAX_ENDPOINTS];
    farena_t arenas[FINTE_MAX_ARENAS];
    ffile_t files[FINTE_MAX_FILES];
    fdir_t dirs[FINTE_MAX_DIRS];
    fnamespace_t namespaces[FINTE_MAX_NAMESPACES];
    fflow_group_t flow_groups[FINTE_MAX_FLOW_GROUPS];
    fdevice_t devices[FINTE_MAX_DEVICES];
    fhandle_t devmgr;
    fstats_t stats;
    fthread_t *throttle;
    fthread_t *sleepers;
    fhandle_t console_default;
    uint64_t boot_cycles;
} finte_core_t;

extern finte_core_t finte_core;

/* Lifecycle. */
void finte_init(void);
void finte_reset(void);
int finte_is_initialized(void);

/* Node factories. Each returns a handle; caps are how authority is obtained. */
fhandle_t finte_console_create(const char *name);
fhandle_t finte_channel_create(const char *name, uint16_t capacity);
/* Create a paired endpoint view over one new channel. out_a/out_b are
 * returned with zero owned references, like finte_channel_create; endpoint
 * nodes hold references to the underlying channel. */
int finte_endpoint_create_pair(const char *name, uint16_t capacity,
                               fhandle_t *out_a, fhandle_t *out_b);
void finte_endpoint_release(fendpoint_t *ep);
int finte_endpoint_is_live(fhandle_t h);
fhandle_t finte_arena_create(const char *name, size_t bytes);
fhandle_t finte_file_create(const char *name, const void *data, size_t size);
fhandle_t finte_dir_create(const char *name);
fret_t finte_dir_add(fhandle_t dir, const char *name, fhandle_t file);
/* Resource-bound namespace views. finte_namespace_create() exposes "/" and is
 * kept for compatibility; create_at() binds the virtual root to root_path.
 * Paths are normalized and may not escape the namespace through "..". */
fhandle_t finte_namespace_create(const char *name);
fhandle_t finte_namespace_create_at(const char *name, const char *root_path);
fhandle_t finte_namespace_compose(const char *name,
                                  const fnamespace_mount_t *mounts,
                                  uint32_t mount_count);
fret_t finte_namespace_lookup(fhandle_t ns, const char **root_out,
                              char *name_out, size_t name_cap);
int finte_namespace_resolve_path(const char *root, const char *path,
                                 char *out, size_t cap);
int finte_namespace_resolve_cap(fhandle_t ns, const char *path,
                                uint32_t need, char *out, size_t cap);
int finte_namespace_contains_real(fhandle_t ns, const char *full,
                                  uint32_t need);
int finte_namespace_is_mount_root(fhandle_t ns, const char *full);

/* Flows are linked images with explicit caps. A Flow owns one or more Threads;
 * the first (primary) Thread runs prog->entry, secondary Threads are added
 * with finte_flow_thread_create(). */
fhandle_t finte_flow_create(const char *name, const fprogram_t *prog,
                            uint32_t fuel, uint8_t persona);
fhandle_t finte_flow_create_mode(const char *name, const fprogram_t *prog,
                                 uint32_t fuel, uint8_t persona,
                                 uint8_t mode);
fret_t finte_flow_start(fhandle_t flow);
fret_t finte_flow_thread_create(fhandle_t flow, const char *name,
                                fthread_entry_t entry, void *arg,
                                uint32_t priority, uint32_t cpu,
                                uint32_t *out_id);
fret_t finte_flow_thread_create_restricted(fhandle_t flow, const char *name,
                                           fthread_entry_t entry, void *arg,
                                           uint32_t priority, uint32_t cpu,
                                           uint32_t cap_slots,
                                           uint32_t cap_rights,
                                           uint32_t *out_id);
/* Create a user-mode Thread in an existing Flow. The kernel entry trampoline
 * switches to the Flow's shared address space and enters EL0/ring 3 at
 * user_entry with user_arg in the first argument register and user_stack as
 * the initial stack pointer. The new Thread receives a private copy of the
 * creator's capability table and FS binding; cap_slots/cap_rights are the
 * inherited and intersected per-Thread capability restrictions. */
fret_t finte_flow_thread_create_user(fhandle_t flow, fthread_entry_t entry,
                                     uint64_t user_entry, uint64_t user_arg,
                                     uint64_t user_stack, uint32_t priority,
                                     uint32_t cpu, uint32_t sig_mask,
                                     uint32_t cap_slots, uint32_t cap_rights,
                                     uint32_t *out_id);
/* Core-internal creation path for compatibility Threads that need to
 * initialize per-Thread execution state (saved user frame, Linux tid/clear
 * child tid/TLS) after inheriting capabilities and before enqueue. */
fret_t finte_flow_thread_create_init(fhandle_t flow, const char *name,
                                     fthread_entry_t entry, void *arg,
                                     uint32_t priority, uint32_t cpu,
                                     fthread_init_t init, void *init_arg,
                                     uint32_t *out_id);
fret_t finte_flow_thread_join(fhandle_t flow, uint32_t thread_id,
                              int *exit_code);
fret_t finte_flow_suspend(fhandle_t flow);
fret_t finte_flow_resume(fhandle_t flow);
fret_t finte_flow_terminate(fhandle_t flow, int code);
int finte_flow_cancelled(fflow_t *flow);
int finte_flow_running_threads(fflow_t *flow);
fhandle_t finte_flow_handle(fflow_t *flow);
fflow_t *finte_flow_current(void);
fflow_t *finte_flow_lookup(fhandle_t flow);
int finte_flow_alive(fhandle_t flow);

/* Optional Flow Groups organize related Flows without granting capabilities. */
fhandle_t finte_flow_group_create(const char *name);
fret_t finte_flow_group_add(fhandle_t group, fhandle_t flow);
fret_t finte_flow_group_remove(fhandle_t group, fhandle_t flow);
fret_t finte_flow_group_suspend(fhandle_t group);
fret_t finte_flow_group_resume(fhandle_t group);
fret_t finte_flow_group_terminate(fhandle_t group, int code);
uint32_t finte_flow_group_count(fhandle_t group);

/* Scheduler. Runs until every flow is dead, or reports a deadlock. */
void finte_run(void);
int finte_run_status(void);
int finte_sched_active(void);
void finte_sched_ap_run(void) __attribute__((noreturn));
void finte_sched_reset(void);
int finte_sched_cpu_has_work(void);
fstats_t finte_get_stats(void);
void finte_dump(const char *title);

/* Global core lock. Blocking verbs release it around the context switch. */
void finte_core_lock(void);
void finte_core_unlock(void);
uint32_t finte_core_lock_suspend(void);
void finte_core_lock_resume(uint32_t depth);

/* Node table. */
fnode_t *finte_node_get(fhandle_t h);
fhandle_t finte_node_alloc(uint16_t type, uint32_t index, uint32_t aux);
void finte_node_ref(fhandle_t h);
void finte_node_unref(fhandle_t h);
uint32_t finte_node_type(fhandle_t h);
uint32_t finte_node_refs(fhandle_t h);

/* Capability table operations. */
/* Resolve the capability table owner for a Flow operation: the running Thread
 * when it belongs to f, otherwise the Flow's primary Thread. */
fthread_t *finte_cap_target_thread(fflow_t *f);
const fthread_t *finte_cap_target_thread_const(const fflow_t *f);
int finte_cap_copy_thread(fthread_t *dst, const fthread_t *src);
void finte_cap_clear_thread(fthread_t *t);
uint16_t finte_cap_table_count(fflow_t *f);
int finte_cap_install(fflow_t *f, fhandle_t h, uint32_t rights);
int finte_cap_install_scoped(fflow_t *f, fhandle_t h, uint32_t rights,
                             uint64_t offset, uint64_t length);
int finte_cap_install_cap(fflow_t *f, const fcap_t *cap);
int finte_cap_install_cap_at(fflow_t *f, uint16_t slot, const fcap_t *cap);
int finte_cap_install_arena_pages(fflow_t *f, fhandle_t arena,
                                  uint32_t first_page, uint32_t pages,
                                  uint32_t rights);
int finte_cap_drop_index(fflow_t *f, uint16_t cap);
int finte_cap_mask_type(fflow_t *f, uint32_t node_type, uint32_t keep_rights);
int finte_cap_revoke(fflow_t *f, uint16_t cap);
int finte_cap_check(fflow_t *f, uint16_t cap, uint32_t need, fcap_t *out);
int finte_cap_thread_slot_ok(fflow_t *f, uint16_t cap);
uint32_t finte_cap_thread_rights(fflow_t *f, uint32_t rights);
void finte_cap_drop_all(fflow_t *f);
int finte_cap_free_slots(fflow_t *f);

/* Channel internals (used by the verb dispatcher and tests). */
fret_t finte_chan_send(fflow_t *f, uint16_t cap, fmsg_t *msg, uint32_t flags);
fret_t finte_chan_recv(fflow_t *f, uint16_t cap, fmsg_t *out, uint32_t flags);
fret_t finte_chan_close(fflow_t *f, uint16_t cap);
void finte_chan_close_by_handle(fhandle_t h);
void finte_chan_release_queue(fchan_t *ch);

/* Flow scheduling primitives. */
void finte_flow_yield(fflow_t *f);
void finte_flow_sleep(fflow_t *f, uint64_t ns);
void finte_flow_wait_scheduled(fflow_t *f);
void finte_flow_block(fflow_t *f, fchan_t *ch, int is_send);
void finte_flow_wait_for(fflow_t *f, fflow_t *target);
void finte_flow_wait_remove_thread(fthread_t *t);
void finte_flow_stop(fflow_t *f);
void finte_flow_exit(fflow_t *f, int code) __attribute__((noreturn));
void finte_sched_wake(fflow_t *f);
void finte_sched_enqueue(fflow_t *f);
void finte_sched_switch_out(fflow_t *f);
void finte_sched_preempt(fflow_t *f);
void finte_sched_sleep(fflow_t *f, uint64_t wake_ns);
void finte_sched_wake_thread(fthread_t *t);
void finte_sched_enqueue_thread(fthread_t *t);
void finte_sched_switch_out_thread(fthread_t *t);
void finte_sched_preempt_thread(fthread_t *t);
void finte_sched_sleep_thread(fthread_t *t, uint64_t wake_ns);
void finte_sched_sleep_block_thread(fthread_t *t, uint64_t wake_ns);
void finte_sched_throttle_thread(fthread_t *t);
fthread_t *finte_thread_current(void);
void finte_thread_release(fthread_t *t);
void finte_sched_tick(void);
int finte_sched_migrate(fflow_t *f, uint32_t target);
void finte_sched_serial_schedule_locked(fflow_t *f);
void finte_sched_remove_thread_locked(fthread_t *t);
void finte_sched_flow_suspend(fflow_t *f);
void finte_sched_flow_resume(fflow_t *f);
void finte_sched_flow_cancel(fflow_t *f);
int finte_sched_flow_busy(fflow_t *f);
void finte_flow_thread_terminated(fthread_t *t, int code);
void finte_flow_refresh_state(fflow_t *f);

/* Arena internals. */
fret_t finte_arena_alloc(farena_t *a, size_t size, size_t align, uint64_t *offset);
fret_t finte_arena_alloc_scoped(farena_t *a, uint64_t offset, uint64_t length,
                                size_t size, size_t align, uint64_t *out);
fret_t finte_arena_reserve(farena_t *a, uint64_t offset, uint64_t length);
fret_t finte_arena_free(farena_t *a, uint64_t offset);
fret_t finte_arena_free_scoped(farena_t *a, uint64_t offset, int scoped);
void finte_arena_destroy(farena_t *a);

#endif /* FINTE_OBJECT_H */
