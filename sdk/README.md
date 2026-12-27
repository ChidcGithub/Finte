# Finte Native SDK (ABI v1.0)

This directory contains the SDK example source; `make sdk` assembles the
complete SDK tree under `build/finte-sdk/` with public headers, x86_64/AArch64
`libfinte` archives, linker scripts, examples, ABI docs and the Finter
ahead-of-time compiler (`finter/finterc.py`), language reference and examples.

Quick start:

```sh
make sdk        # assemble build/finte-sdk/
make sdk-test   # compile examples for both arches and run QEMU SDK test
```

An application starts with ABI negotiation and uses explicit capabilities:

```c
#include <finte_abi.h>
#include <service.h>
#include <stdio.h>

int main(void)
{
    finte_abi_info_t info;
    if (finte_abi_query(0, &info) != 0 ||
        info.abi_major != FINTE_ABI_MAJOR || info.magic != FINTE_ABI_MAGIC) {
        printf("ABI mismatch\n");
        return 1;
    }
    if (finte_abi_require(FINTE_ABI_MAJOR, FINTE_ABI_MINOR,
                          FINTE_ABI_FEATURE_CAPABILITIES |
                          FINTE_ABI_FEATURE_ENDPOINTS |
                          FINTE_ABI_FEATURE_TAGS) != 0) {
        return 1;
    }
    return 0;
}
```

See `build/finte-sdk/README.md`, `docs/sdk.md`, `docs/abi.md` and
`docs/userlib.md` for the full app contract, register ABI, syscall numbers,
capability rules, libc subset, versioning/migration policy and examples.
