#include <finte_abi.h>
#include "syscall.h"

int finte_abi_query_ex(unsigned requested_major, unsigned requested_features,
                       unsigned struct_size, finte_abi_info_t *out)
{
    if (!out) {
        return -1;
    }
    long r = fuser_syscall6(FINTE_SYS_ABI_INFO, (long)requested_major,
                            (long)out, (long)struct_size,
                            (long)requested_features, 0, 0);
    return r < 0 ? -1 : 0;
}

int finte_abi_query(unsigned requested_major, finte_abi_info_t *out)
{
    return finte_abi_query_ex(requested_major, 0, sizeof(finte_abi_info_t),
                              out);
}

int finte_abi_require(unsigned major, unsigned minor, unsigned features)
{
    finte_abi_info_t info;
    if (finte_abi_query_ex(major, features, sizeof(info), &info) != 0) {
        return -1;
    }
    if (info.magic != FINTE_ABI_MAGIC ||
        info.abi_major != FINTE_ABI_MAJOR || info.abi_minor < minor ||
        info.struct_size < FINTE_ABI_INFO_SIZE ||
        info.pointer_bits != FINTE_ABI_POINTER_BITS ||
        info.page_size != FINTE_ABI_PAGE_SIZE ||
        (info.features & features) != features) {
        return -1;
    }
    return 0;
}
