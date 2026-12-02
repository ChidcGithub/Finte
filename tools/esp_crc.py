"""FNV-1a manifests for the UEFI loader's primary/recovery files."""

CRC_MANIFESTS = {
    "EFI/FINTE/KERNEL.BIN": "EFI/FINTE/KERNEL.CRC",
    "EFI/FINTE/KERNEL.ELF": "EFI/FINTE/KERNEL.CRC",
    "EFI/FINTE/KERNEL.BAK": "EFI/FINTE/KBAK.CRC",
    "EFI/FINTE/RAMDISK.BIN": "EFI/FINTE/RAMDISK.CRC",
    "EFI/FINTE/RAMDISK.BAK": "EFI/FINTE/RBAK.CRC",
}


def fnv1a(data: bytes) -> int:
    h = 2166136261
    for b in data:
        h ^= b
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def add_manifests(files: dict[str, bytes]) -> None:
    for source, manifest in CRC_MANIFESTS.items():
        if source in files:
            files[manifest] = f"{fnv1a(files[source]):08x}\n".encode("ascii")
