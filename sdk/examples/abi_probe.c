/* Native SDK ABI probe / example application.
 *
 * Built only against the packaged SDK headers and libfinte archive. It
 * negotiates ABI v1.0, exercises endpoint/tag IPC with explicit rights, and
 * verifies the read-only namespace contract. Runs as init.elf in the
 * dedicated SDK QEMU image. */
#include <finte_abi.h>
#include <service.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

struct abi_info_ext {
    finte_abi_info_t info;
    unsigned long long tail[2];
};

int main(void)
{
    int ok = 1;
    finte_abi_info_t info;
    memset(&info, 0, sizeof(info));

    if (finte_abi_query(0, &info) == 0 &&
        info.magic == FINTE_ABI_MAGIC &&
        info.abi_major == FINTE_ABI_MAJOR &&
        info.struct_size >= FINTE_ABI_INFO_SIZE &&
        info.pointer_bits == FINTE_ABI_POINTER_BITS &&
        info.page_size == FINTE_ABI_PAGE_SIZE &&
        info.max_syscall == FINTE_SYS_DEV_RESET &&
        (info.features & FINTE_ABI_SUPPORTED_FEATURES) ==
            FINTE_ABI_SUPPORTED_FEATURES) {
        printf("[sdk] abi query=OK abi=%u.%u max=%u features=0x%x\n",
               info.abi_major, info.abi_minor, info.max_syscall,
               info.features);
    } else {
        printf("[sdk] FAIL abi query\n");
        ok = 0;
    }

    unsigned need = FINTE_ABI_FEATURE_CAPABILITIES |
                    FINTE_ABI_FEATURE_CHANNELS |
                    FINTE_ABI_FEATURE_ENDPOINTS |
                    FINTE_ABI_FEATURE_TAGS |
                    FINTE_ABI_FEATURE_SERVICE_DISCOVERY |
                    FINTE_ABI_FEATURE_FS_SERVICE |
                    FINTE_ABI_FEATURE_DEVICES;
    if (finte_abi_require(FINTE_ABI_MAJOR, FINTE_ABI_MINOR, need) == 0) {
        printf("[sdk] abi require=OK\n");
    } else {
        printf("[sdk] FAIL abi require\n");
        ok = 0;
    }

    if (finte_abi_query(99, &info) < 0 &&
        finte_abi_query_ex(FINTE_ABI_MAJOR, 1u << 31, sizeof(info),
                           &info) < 0 &&
        finte_abi_query_ex(FINTE_ABI_MAJOR, 0, 8, &info) < 0) {
        printf("[sdk] abi reject=OK\n");
    } else {
        printf("[sdk] FAIL abi reject\n");
        ok = 0;
    }

    struct abi_info_ext ext;
    memset(&ext, 0xA5, sizeof(ext));
    if (finte_abi_query_ex(FINTE_ABI_MAJOR, 0, sizeof(ext),
                           &ext.info) == 0 &&
        ext.tail[0] == 0 && ext.tail[1] == 0) {
        printf("[sdk] abi tail=OK\n");
    } else {
        printf("[sdk] FAIL abi tail zero-fill\n");
        ok = 0;
    }

    int a = -1;
    int b = -1;
    if (channel_create_pair(CAP_RIGHT_SEND | CAP_RIGHT_RECV | CAP_RIGHT_CONTROL,
                            CAP_RIGHT_SEND | CAP_RIGHT_RECV | CAP_RIGHT_CONTROL,
                            4, &a, &b) != 0) {
        printf("[sdk] FAIL endpoint create\n");
        ok = 0;
    } else {
        char buf[8];
        unsigned tag = 0;
        chan_info_t ci;
        if (ipc_send_tag(b, "sdk", 3, 0x12345678u) == 3 &&
            ipc_recv_tag(a, buf, sizeof(buf), &tag) == 3 &&
            tag == 0x12345678u && memcmp(buf, "sdk", 3) == 0 &&
            channel_close(b) == 0 &&
            chan_info(a, &ci) == 0 &&
            (ci.flags & FCHAN_INFO_ENDPOINT) != 0 &&
            (ci.flags & FCHAN_INFO_PEER_CLOSED) != 0 &&
            ipc_recv_tag(a, buf, sizeof(buf), &tag) < 0 &&
            ipc_send_tag(a, "x", 1, 1) < 0) {
            printf("[sdk] endpoints/tags=OK\n");
        } else {
            printf("[sdk] FAIL endpoints/tags\n");
            ok = 0;
        }
        (void)cap_drop(a);
        (void)cap_drop(b);
    }

    int fd = open("/hello.txt", O_RDONLY);
    char fbuf[16];
    long n = fd >= 0 ? read(fd, fbuf, sizeof(fbuf)) : -1;
    if (fd >= 0) {
        close(fd);
    }
    int write_fd = open("/sdk-write-test", O_WRONLY | O_CREAT | O_TRUNC);
    if (write_fd >= 0) {
        close(write_fd);
    }
    if (n >= 5 && memcmp(fbuf, "Hello", 5) == 0 && write_fd < 0) {
        printf("[sdk] namespace=OK\n");
    } else {
        printf("[sdk] FAIL namespace contract\n");
        ok = 0;
    }

    service_audit_t au;
    if (service_audit(&au) == 0) {
        printf("[sdk] service audit=OK\n");
    } else {
        printf("[sdk] FAIL service audit\n");
        ok = 0;
    }

    if (ok) {
        printf("[sdk] PASS\n");
        return 0;
    }
    printf("[sdk] FAIL\n");
    return 1;
}
