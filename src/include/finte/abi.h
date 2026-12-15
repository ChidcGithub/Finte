/* Finte native ABI v1.0 public contract.
 *
 * This header is shared by the kernel ABI handler, the native user library and
 * the packaged SDK. Keep it freestanding and dependency-free. The ABI version
 * is independent of the kernel release version. */
#ifndef FINTE_ABI_H
#define FINTE_ABI_H

#define FINTE_ABI_MAJOR 1u
#define FINTE_ABI_MINOR 0u
#define FINTE_ABI_MAGIC 0x46494E5445414249ull /* "FINTEABI" */
#define FINTE_ABI_INFO_SIZE 48u
#define FINTE_ABI_POINTER_BITS 64u
#define FINTE_ABI_PAGE_SIZE 4096u
#define FINTE_ABI_MAX_SYSCALL 270u

/* Feature bits returned by ABI_INFO and negotiated by required-feature masks. */
#define FINTE_ABI_FEATURE_CAPABILITIES    (1u << 0)
#define FINTE_ABI_FEATURE_CHANNELS        (1u << 1)
#define FINTE_ABI_FEATURE_ENDPOINTS       (1u << 2)
#define FINTE_ABI_FEATURE_TAGS            (1u << 3)
#define FINTE_ABI_FEATURE_SERVICE_DISCOVERY (1u << 4)
#define FINTE_ABI_FEATURE_SERVICE_AUDIT   (1u << 5)
#define FINTE_ABI_FEATURE_FS_SERVICE      (1u << 6)
#define FINTE_ABI_FEATURE_DEVICES         (1u << 7)
#define FINTE_ABI_FEATURE_SIGNALS         (1u << 8)
#define FINTE_ABI_FEATURE_MMAP            (1u << 9)
#define FINTE_ABI_FEATURE_PIPES           (1u << 10)
#define FINTE_ABI_FEATURE_NETWORK         (1u << 11)
#define FINTE_ABI_FEATURE_SWAP            (1u << 12)
#define FINTE_ABI_FEATURE_THREADS         (1u << 13)
#define FINTE_ABI_FEATURE_FLOW_GROUPS     (1u << 14)
#define FINTE_ABI_FEATURE_THREAD_CAPS     (1u << 15)
#define FINTE_ABI_FEATURE_NS_MOUNTS       (1u << 16)
#define FINTE_ABI_FEATURE_FS_BRIDGE       (1u << 17)
#define FINTE_ABI_FEATURE_IPC_CAP_MSG     (1u << 18)
#define FINTE_ABI_SUPPORTED_FEATURES                                      \
    (FINTE_ABI_FEATURE_CAPABILITIES | FINTE_ABI_FEATURE_CHANNELS |        \
     FINTE_ABI_FEATURE_ENDPOINTS | FINTE_ABI_FEATURE_TAGS |               \
     FINTE_ABI_FEATURE_SERVICE_DISCOVERY |                                \
     FINTE_ABI_FEATURE_SERVICE_AUDIT | FINTE_ABI_FEATURE_FS_SERVICE |     \
     FINTE_ABI_FEATURE_DEVICES | FINTE_ABI_FEATURE_SIGNALS |              \
     FINTE_ABI_FEATURE_MMAP | FINTE_ABI_FEATURE_PIPES |                   \
     FINTE_ABI_FEATURE_NETWORK | FINTE_ABI_FEATURE_SWAP |                 \
     FINTE_ABI_FEATURE_THREADS | FINTE_ABI_FEATURE_FLOW_GROUPS |          \
     FINTE_ABI_FEATURE_THREAD_CAPS | FINTE_ABI_FEATURE_NS_MOUNTS |        \
     FINTE_ABI_FEATURE_FS_BRIDGE | FINTE_ABI_FEATURE_IPC_CAP_MSG)

/* THREAD_CREATE (231) a3 flag: when set, a4/a5 are per-Thread capability
 * restriction masks (allowed Thread capability slots and allowed rights). */
#define FINTE_THREAD_CREATE_RESTRICT 0x1u
#define FINTE_THREAD_CAP_ALL_SLOTS   0xFFFFFFFFu
#define FINTE_THREAD_CAP_ALL_RIGHTS  0x3FFFu

/* Frozen native syscall numbers (never reused). */
#define FINTE_SYS_WRITE                 1
#define FINTE_SYS_READ                  3
#define FINTE_SYS_OPEN                  4
#define FINTE_SYS_CLOSE                 5
#define FINTE_SYS_LSEEK                 6
#define FINTE_SYS_MMAP                  7
#define FINTE_SYS_MUNMAP                8
#define FINTE_SYS_FORK                  9
#define FINTE_SYS_EXEC                  10
#define FINTE_SYS_KILL                  11
#define FINTE_SYS_SIGNAL                12
#define FINTE_SYS_SIGRETURN             13
#define FINTE_SYS_WRITE_FD              14
#define FINTE_SYS_SERVICE_REG           15
#define FINTE_SYS_SERVICE_LOOK          16
#define FINTE_SYS_SERVICE_UNREG         17
#define FINTE_SYS_DYNSVC                18
#define FINTE_SYS_MMAP_FILE             19
#define FINTE_SYS_EXEC_ARGS             20
#define FINTE_SYS_PIPE                  21
#define FINTE_SYS_SYNC                  22
#define FINTE_SYS_MINCORE               27
#define FINTE_SYS_MADVISE               28
#define FINTE_SYS_DUP                   32
#define FINTE_SYS_DUP2                  33
#define FINTE_SYS_CAP_DROP              34
#define FINTE_SYS_CAP_MASK_TYPE         35
#define FINTE_SYS_GETITIMER             36
#define FINTE_SYS_ALARM                 37
#define FINTE_SYS_SETITIMER             38
#define FINTE_SYS_GETPID                39
#define FINTE_SYS_WAITPID               40
#define FINTE_SYS_SIGPROCMASK           41
#define FINTE_SYS_SETPGID               42
#define FINTE_SYS_GETPGRP               43
#define FINTE_SYS_EXIT                  60
#define FINTE_SYS_FCNTL                 72
#define FINTE_SYS_SWAPON                167
#define FINTE_SYS_SWAPOFF               168
#define FINTE_SYS_TIME                  200
#define FINTE_SYS_SLEEP                 201
#define FINTE_SYS_YIELD                 202
#define FINTE_SYS_IPC_SEND              210
#define FINTE_SYS_IPC_RECV              211
#define FINTE_SYS_IPC_SEND_CAP          212
#define FINTE_SYS_IPC_RECV_CAP          213
#define FINTE_SYS_CHAN_CREATE           214
#define FINTE_SYS_IPC_SEND_TAG          215
#define FINTE_SYS_IPC_RECV_TAG          216
#define FINTE_SYS_CHAN_INFO             217
#define FINTE_SYS_CHAN_ENDPOINT_CREATE  218
#define FINTE_SYS_CHAN_CLOSE            219
#define FINTE_SYS_SHM_ADDR              220
#define FINTE_SYS_SERVICE_AUDIT         221
#define FINTE_SYS_ABI_INFO              222
#define FINTE_SYS_FLOW_GROUP_CREATE     223
#define FINTE_SYS_FLOW_GROUP_ADD        224
#define FINTE_SYS_FLOW_GROUP_REMOVE     225
#define FINTE_SYS_FLOW_GROUP_COUNT      226
#define FINTE_SYS_FLOW_GROUP_SUSPEND    227
#define FINTE_SYS_FLOW_GROUP_RESUME     228
#define FINTE_SYS_FLOW_GROUP_TERMINATE  229
#define FINTE_SYS_ARENA_MAP             230
#define FINTE_SYS_THREAD_CREATE         231
#define FINTE_SYS_THREAD_JOIN           232
#define FINTE_SYS_THREAD_EXIT           233
#define FINTE_SYS_FLOW_SELF_CAP         234
#define FINTE_SYS_FLOW_INFO_CAP         235
#define FINTE_SYS_FLOW_SUSPEND_CAP      236
#define FINTE_SYS_FLOW_RESUME_CAP       237
#define FINTE_SYS_FLOW_TERMINATE_CAP    238
#define FINTE_SYS_THREAD_SET_TLS        239
#define FINTE_SYS_SOCKET                240
#define FINTE_SYS_CONNECT               241
#define FINTE_SYS_SEND                  242
#define FINTE_SYS_RECV                  243
#define FINTE_SYS_BIND                  244
#define FINTE_SYS_SENDTO                245
#define FINTE_SYS_RECVFROM              246
#define FINTE_SYS_FS_OPEN_CRED          247
#define FINTE_SYS_FS_NS_ROOT            250
#define FINTE_SYS_FS_OPEN               251
#define FINTE_SYS_FS_STAT               252
#define FINTE_SYS_FD_FROM_CAP           253
#define FINTE_SYS_FS_RENAME             254
#define FINTE_SYS_FS_UNLINK             255
#define FINTE_SYS_THREAD_GET_TLS        256
#define FINTE_SYS_FS_RESOLVE            257
#define FINTE_SYS_NS_COMPOSE            258
#define FINTE_SYS_FS_BIND               259
#define FINTE_SYS_DEV_COUNT             260
#define FINTE_SYS_DEV_INFO              261
#define FINTE_SYS_DEV_CLAIM             262
#define FINTE_SYS_DEV_MMIO_MAP          263
#define FINTE_SYS_DEV_DMA_ALLOC         264
#define FINTE_SYS_DEV_QUEUE_ALLOC       265
#define FINTE_SYS_DEV_IRQ_BIND          266
#define FINTE_SYS_DEV_IRQ_ACK           267
#define FINTE_SYS_DEV_FAULT_INFO        268
#define FINTE_SYS_DEV_RELEASE           269
#define FINTE_SYS_DEV_RESET             270

/* Version/feature negotiation result. Callers should zero-initialize the
 * structure; a newer kernel zero-fills any caller-requested tail bytes. */
typedef struct finte_abi_info {
    unsigned long long magic;
    unsigned long long kernel_version;
    unsigned abi_major;
    unsigned abi_minor;
    unsigned struct_size;
    unsigned pointer_bits;
    unsigned page_size;
    unsigned max_syscall;
    unsigned features;
    unsigned flags;
} finte_abi_info_t;

/* Native Flow/Thread inspection layout (syscall 235 FLOW_INFO_CAP). The
 * layout matches the kernel's internal fflow_info_t; callers should
 * zero-initialize the structure. */
#define FINTE_ABI_FLOW_INFO_SIZE 80u
#define FINTE_ABI_FLOW_MODE_SERIAL   0u
#define FINTE_ABI_FLOW_MODE_PARALLEL 1u
#define FINTE_ABI_FLOW_STATE_READY       1u
#define FINTE_ABI_FLOW_STATE_RUNNING     2u
#define FINTE_ABI_FLOW_STATE_BLOCKED     3u
#define FINTE_ABI_FLOW_STATE_SLEEPING    4u
#define FINTE_ABI_FLOW_STATE_THROTTLED   5u
#define FINTE_ABI_FLOW_STATE_DEAD        6u
#define FINTE_ABI_FLOW_STATE_CREATED     7u
#define FINTE_ABI_FLOW_STATE_SUSPENDED   8u
#define FINTE_ABI_FLOW_STATE_TERMINATING 9u
#define FINTE_ABI_FLOW_FLAG_SUSPENDED    0x01u
#define FINTE_ABI_FLOW_FLAG_TERMINATING  0x02u

/* Namespace mount composition (syscall 258 NS_COMPOSE). Each spec mounts the
 * source namespace capability's view under a canonical virtual mount point.
 * The 96-byte path limit matches the kernel disk path window. */
#define FINTE_ABI_NS_MAX_MOUNTS 12u
#define FINTE_ABI_NS_PATH_MAX   96u
/* Launcher-installed FS-service bridge endpoint slots. Services that inherit
 * these one-shot execution capabilities drop them once initialized. */
#define FINTE_ABI_FS_BRIDGE_REQ_CAP 30u
#define FINTE_ABI_FS_BRIDGE_REP_CAP 31u
typedef struct finte_ns_mount_spec {
    unsigned source_cap;
    unsigned flags;
    char vpath[FINTE_ABI_NS_PATH_MAX];
} finte_ns_mount_spec_t;

typedef struct finte_flow_info {
    unsigned long long handle;
    unsigned state;
    unsigned persona;
    unsigned fuel;
    unsigned fuel_max;
    unsigned caps;
    unsigned pad;
    char name[24];
    unsigned mode;
    unsigned threads;
    unsigned live_threads;
    unsigned running_threads;
    unsigned flags;
    unsigned pad2;
} finte_flow_info_t;

int finte_abi_query(unsigned requested_major, finte_abi_info_t *out);
int finte_abi_query_ex(unsigned requested_major, unsigned requested_features,
                       unsigned struct_size, finte_abi_info_t *out);
int finte_abi_require(unsigned major, unsigned minor, unsigned features);

#endif /* FINTE_ABI_H */
