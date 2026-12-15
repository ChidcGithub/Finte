# Disk manager

Finte has a small disk manager. It enumerates block devices, parses MBR and GPT
partition tables, mounts FAT32, NTFS, ext4 and the native **lfc1** format, and
routes absolute shell paths to mounted filesystems. lfc1, ext4, FAT32 and NTFS
are writable; NTFS uses resident data for small files and one or more
allocated runs for larger files.

The design goal is not to replace Linux's block layer. It is to make the
filesystems that carry real data usable from a from-scratch kernel, safely and
with very little code.

```text
shell path (/mnt/docs/file)
        |
   mount table  (longest prefix)
        |
  fs driver: ntfs | ext4 | lfc1
        |
  partition: hd0p1 ... hd0pN
        |
  block HAL: ATA PIO (BIOS) | AHCI DMA (UEFI)
             | firmware Block I/O (only if fw_services) | host image files
```

## Commands

```text
disks                     list block devices
parts                     list partitions
mount                     list active mounts
mount <dev> <dir> [fs]    mount; fs is auto-detected when omitted
umount <dir>              unmount (flushes lfc1)
fsinfo <dir>              filesystem type, label, size, usage
df [dir]                  usage for one mount or all mounts
cd <dir>                  change the disk working directory
pwd                       print the disk working directory
ls [path]                 ramdisk in /; disk path otherwise
cat <path>                ramdisk or mounted file
stat <path>               size and type
write <path> <text...>    create/truncate and write a file
mkdir <dir>               create a directory
rm <path>                 remove a file or empty directory
touch <path>              create an empty file
cp <src> <dst>            copy ramdisk/disk to disk
mv <src> <dst>            rename on one filesystem
head <file> [lines]       first lines
tail <file> [lines]       last lines
hexdump <file>            hex and ASCII dump
tree [dir]                recursive listing
sync                      flush every writable mount
```

Absolute paths always address the disk. Relative paths use the current disk
directory once `cd` has left `/`; at `/`, bare names address the boot ramdisk.
This keeps `ls`, `cat hello.txt` and `stat` working against the ramdisk without
a second namespace.

Example with a USB test disk:

```text
finte> disks
hd0  65.0 MiB  sector=512  MBR  partitions=1
hd1  64.0 MiB  sector=512  MBR  partitions=3

finte> parts
hd0p1  64.0 MiB  start=2048  efi system  "partition 1"
hd1p1   8.0 MiB  start=2048  lfc1        "partition 1"
hd1p2  20.0 MiB  start=18432 linux       "partition 2"
hd1p3  20.0 MiB  start=59392 ntfs/exfat  "partition 3"

finte> mount hd1p1 /mnt
mounted hd1p1 on /mnt type=lfc1 label=FINTE_LFC1

finte> cd /mnt
finte> write notes.txt lfc1 is writable
finte> cat notes.txt
lfc1 is writable
finte> df
hd1p1 on /mnt: lfc1 8.0 MiB free=7.9 MiB

finte> umount /mnt
unmounted /mnt
```

Names are assigned by discovery order: `hd0`, `hd1`, ...; partitions are
`hd0p1` through `hd0pN`. A whole-disk filesystem with no partition table is
mounted as `hd0`. Mount points are longest-prefix matched, so nested mounts are
possible.

The first `disks`, `parts` or `mount` call scans the hardware. Boot does not
block on disk probing.

## Block devices

| Platform | Driver | Notes |
| --- | --- | --- |
| BIOS / SeaBIOS | ATA PIO | primary/secondary, master/slave; LBA28 and LBA48; up to 4 drives |
| UEFI / q35 | AHCI DMA | PCI class `0x010601`; SATA disks; up to 8 devices |
| UEFI firmware | Block I/O protocol | Only if `fw_services`; inactive for current loaders |
| arm64 QEMU `virt` | virtio-mmio block | Legacy v1 and modern v2 transports, polled, 512-byte sectors; scans 32 slots at `0x0A000000` |
| Host simulator | raw image files | `finte disk <image> ...` and the test scripts |

BIOS builds identity-map the first 1 GiB, so AHCI BARs above that range are not
probed there. AHCI is used on the UEFI path, which keeps OVMF's mappings.

Firmware block devices are appended after native ATA/AHCI and virtio-mmio
devices only when the boot producer sets `fw_services`. Current x86 and arm64
UEFI loaders exit boot services and clear it, so the runtime uses native
ATA/AHCI on x86 and virtio-mmio on arm64. The firmware Block I/O path remains
for a future producer that keeps firmware services.

Firmware calls would require the firmware IDT and interrupts, while the kernel
runs on its own IDT. `hal_fw_begin()` / `hal_fw_end()` temporarily switch IDTs,
save and restore the caller's interrupt state, and let the firmware service its
own timer and device interrupts. This path is inactive for current loaders.

## Partition tables

- **MBR**: four primary entries, extended partitions/EBR chains, LBA starts and
  sizes. Type `0x4C` is the suggested lfc1 type.
- **GPT**: protective MBR, header at LBA 1, 128-byte entries, 64-bit start/end
  LBAs, partition names (ASCII display). Common type GUIDs are labelled:
  EFI system, Microsoft basic data, Linux filesystem, and lfc1.
- **Raw**: if no valid partition table is found, the whole device is exposed as
  one partition starting at LBA 0.

Sector size is currently 512 bytes for partition parsing. Filesystem block
sizes are independent (lfc1 4 KiB, ext4 4 KiB in the tests, NTFS 4 KiB
clusters).

## NTFS (writable subset)

The driver implements the parts needed to walk, read and modify a normal NTFS
volume:

- boot sector geometry, cluster size, MFT location;
- `$MFT` record 0 and its non-resident `$DATA` runlist;
- FILE records with update-sequence-array fixups;
- resident and non-resident unnamed `$DATA` attributes;
- runlist decoding, including sparse runs;
- `$INDEX_ROOT` and `$INDEX_ALLOCATION` for `$I30` directories;
- FILE_NAME keys, directory entry deduplication by MFT reference;
- volume label from `$VOLUME_NAME`.

Write support is deliberately narrow but on-disk correct:

- allocate a free MFT record from `$MFT`'s `$BITMAP`, write a FILE record with
  `$STANDARD_INFORMATION`, `$FILE_NAME` and an unnamed `$DATA`, and update the
  bit;
- insert and remove sorted `$I30` entries in `$INDEX_ROOT` or an existing
  `$INDEX_ALLOCATION` block, without allocating a new index block;
- `create`, `write`, `truncate` to zero, same-directory `rename` and `unlink`
  for files, updating both the FILE record and its index key;
- allocate one or more free runs through the volume `$Bitmap` when a file
  outgrows its resident data, encode a multi-run `$DATA` runlist, zero new
  clusters and copy the old contents into VCN order; free all old runs and
  data clusters on truncate/unlink/grow;
- create directories by writing a FILE record with an `$INDEX_ROOT` value
  that has room for several entries; files and nested directories can then be
  inserted into that resident index;
- apply the update-sequence array on every record write.

Unsupported: allocating a new `$INDEX_ALLOCATION` block (so a directory index
that fills its resident root cannot grow), directory rename or unlink,
compressed or encrypted files, alternate data streams, attribute lists that
move attributes to extension records, journal replay, and NTFS transactions.
Encountering one of those returns a clean error rather than guessing.
Non-ASCII names are displayed as `?`; ASCII names round-trip.
`make ntfs-write-test` exercises the host path and `make qemu-ntfs-write-test`
the booted shell; both finish with `ntfsfix -n`, and the host test mounts the
result with `ntfs-3g` when FUSE is available. The host test also forces a
fragmented free-space layout and checks that the resulting file uses more than
one data run.

## FAT32 (writable)

- 512-byte sectors, the FAT32 BPB, both FAT copies, FSInfo and its backup;
- cluster-chain allocation and freeing, directory growth by appending a
  cluster to the parent chain;
- `create`, `write`, `truncate`, `unlink`, same-directory `rename` and
  `mkdir` with `.` and `..` entries;
- 8.3 short names; existing long-name entries are skipped on read and removal
  but new files are given unique 8.3 names.

The driver accepts FAT32 volumes only (not FAT12/16 or exFAT), uses the first
FAT for reads and writes every FAT copy, and records free/next clusters in
FSInfo. `make fat-test` creates a 256 MiB image, exercises every operation and
runs `fsck.fat -n`.

## ext4 (writable)

Reads:

- superblock, feature checks, 64-bit block numbers;
- group descriptors, including 64-byte descriptors with `bg_inode_table_hi`;
- inode table and inode fields used for size/mode/uid/gid/mtime/extents;
- extent trees of any depth, unwritten extents, sparse holes;
- direct and single-indirect block maps as a fallback for ext2/3-style inodes;
- linear directory entries in every data block, including htree leaf blocks
  and the ext4 directory checksum tail.

Writes (extent volumes with a clean journal):

- `create`, `write`, `truncate`, `unlink`, `rename` and `mkdir`;
- inode mode/uid/gid/mtime are exposed through `stat`, and writes/truncates
  refresh mtime;
- inode and block allocation from the on-disk bitmaps, with group-descriptor
  and superblock free counts updated;
- one contiguous run per allocation when possible, up to four inline extents
  per file;
- linear directory insertion, splitting and one-block growth;
- `metadata_csum` updates for the superblock, group descriptors, block and
  inode bitmaps, inodes and directory tails; volumes without `metadata_csum`
  are also accepted;
- files up to 4 MiB, with sequential appends extending the last extent in
  place.

Journal replay is not implemented. A volume whose jbd2 journal has
`s_start != 0` mounts read-only and refuses writes. The kernel does not add
transactions to the journal, so an interrupted ext4 write can require
`e2fsck`; a completed write leaves a consistent volume. Inline data, `meta_bg`,
encrypted/casefolded directories, bigalloc, htree directory updates and extent
trees with more than four inline entries are refused for writes. Typical
`mke2fs` volumes with `extent`, `64bit`, `flex_bg`, `dir_index` and
`metadata_csum` work; unsupported incompatible features are rejected at mount
time.

## lfc1 (writable)

**lfc1** is Finte's own format. It is deliberately tiny and optimized for
sequential read speed:

- no inode table, allocation bitmap or indirect blocks; a reserved tail journal
  holds superblock commits and a data redo record;
- one contiguous extent per file;
- 32-byte directory entries sorted by name, carrying mode, uid, gid and mtime;
- 4 KiB metadata alignment; 512-byte sector addressing;
- FNV-1a checksums over the superblock, journal records and redo payload.

Version 1 is read-only. Version 2 adds copy-on-write updates and a two-slot
write-ahead journal for the superblock commit. Version 3 adds a data redo
record. Version 4 adds incremental sync: only changed extents are rewritten,
and a free-space list reuses extents released by earlier commits. Version 5
adds POSIX mode, uid, gid and mtime to each directory entry; writable v4
volumes are upgraded to v5 on mount and rewritten with v5 metadata.
`mklfc1.py` writes v5. Mounting loads the whole tree into RAM: at most
**8192 nodes**, **256 MiB of file data**, **256 KiB per directory blob**,
depth 24, and 255-byte names. v5 also caps a single file at the volume's
recorded extent limit, roughly one third of the data area; the builder and
`lfc1ck.py` enforce it. Sync reuses extents released by earlier commits; if
fragmented gaps cannot satisfy a dirty write, a compaction fallback repacks
all live extents into one contiguous run through the data redo path. The source builder accepts a `.lfc1-meta.json` manifest mapping
paths to `mode`, `uid`, `gid` and `mtime`; files default to `0644` and
directories to `0755` with uid/gid 0.

### On-disk layout

| Offset | Size | Meaning |
| --- | --- | --- |
| 0 | 512 | superblock |
| 4096 | variable | root directory blob (4 KiB aligned) |
| ... | variable | child directory blobs |
| aligned | variable | one contiguous extent per file |

Superblock (little-endian):

| Offset | Size | Field |
| --- | --- | --- |
| 0x00 | 4 | magic `LFC1` |
| 0x04 | 2 | version (1, 2, 3, 4 or 5) |
| 0x06 | 2 | flags (bit 0 = checksum present) |
| 0x08 | 4 | block size (4096) |
| 0x0C | 4 | total 512-byte sectors |
| 0x10 | 4 | root directory start sector |
| 0x14 | 4 | root directory size in bytes |
| 0x18 | 4 | first data sector from the builder |
| 0x1C | 32 | label, NUL padded |
| 0x3C | 16 | UUID |
| 0x4C | 8 | creation time (0 for reproducible images) |
| 0x54 | 4 | highest live extent end (v4/v5 high-water) |
| 0x58 | 4 | generation (incremented on each sync) |
| 0x5C | 4 | free sectors in the data area |
| 0x60 | 4 | journal start sector |
| 0x64 | 4 | journal length in sectors |
| 0x68 | 4 | last committed journal sequence |
| 0x6C | 4 | journal flags (bit 0 = data redo record) |
| 0x70 | 4 | maximum extent size in bytes |
| 0x74 | 392 | reserved |
| 0x1FC | 4 | FNV-1a checksum of bytes 0..507 |

The journal region is laid out as:

| Journal offset | Size | Meaning |
| --- | --- | --- |
| 0 | 2 sectors | superblock commit slot 0 |
| 2 | 2 sectors | superblock commit slot 1 |
| 4 | 1 sector | data redo header |
| 5 | remaining | one data extent payload |

The two commit slots alternate by generation. The v3/v4 data record holds one
extent, its target sector, length and FNV-1a checksum.

Directory blob:

```text
header: magic "LDR1" (4), count (4), names_off (4), flags (4)
entries: count * 16 bytes
names:   concatenated, no NUL terminators
```

Each entry:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | name offset in the name pool |
| 4 | 4 | file/directory start sector |
| 8 | 4 | size in bytes |
| 12 | 1 | flags (bit 0 = directory) |
| 13 | 1 | name length |
| 14 | 2 | reserved |

Entries are sorted by byte-wise name order on disk. The kernel loads the tree
into RAM on mount, so lookups walk the in-memory child list and file reads copy
from the cached extent.

### Writes and sync

Writes are copy-on-write and incremental:

1. `create`, `write`, `truncate`, `mkdir`, `unlink` and `rename` update the
   in-memory tree only. A changed file, and every directory whose blob would
   change, is marked dirty.
2. Mount builds a sorted free list by walking the live extents. `sync`
   best-fit allocates a new contiguous extent for each dirty file or directory
   from that list; unchanged files keep their old extents.
3. Every new extent is written to the data redo record, flushed, checkpointed
   to its final sector, and flushed again.
4. The new superblock, with a higher generation, is written to the alternate
   commit slot and committed with an FNV-1a record checksum. The commit is
   flushed; only then is sector 0 updated and flushed.
5. The superblock write is last. If a sync fails before it, the previous tree
   and superblock remain valid. New extents were allocated from free space and
   are simply ignored.
6. After the commit the old extents of the rewritten nodes become free and are
   reused by later syncs.
7. Mount replays the newest valid commit slot whose sequence is ahead of the
   superblock. It then checks the data redo record: a record ahead of the
   superblock is replayed, and a record at the current generation has its
   target checksum verified and is replayed if the checkpoint was lost. Torn
   or stale records are ignored.
8. Mount rebuilds the free list from the live tree and recomputes the
   high-water sector and free count.

Each file has one contiguous extent, so a rewrite needs a free run of that
size. The old extent cannot be reused until the commit, so rewriting a file
temporarily needs room for a second copy. Allocation failure returns
`FINTE_ERR_NOMEM` and leaves the previous tree intact. There is no in-kernel
compaction; `lfc1ck.py --compact` rewrites an image from the host.

The redo record holds **one extent**. Earlier extents are made durable by the
flush after each checkpoint, before the superblock can commit. The record is
therefore a repair log for the most recently written extent, not a log of the
whole transaction.

`lfc1ck.py` validates the superblock checksum, version 4 extent and journal
bounds, directory magic and sorting, extents inside the image, overlaps,
`next_free`, and the free-sector count. `--list` prints the tree; `--compact`
writes a host-compacted copy.

Writes go through the block layer, which keeps an **8-entry, 4 KiB read-through
cache**. Any write invalidates all cache entries for that mount. The cache turns
directory and extent reads into single sector reads; it does not cache file data
after the mount has loaded it into RAM.

### Capability file handles

Opened files are nodes in the core table and are handed to callers as
capabilities:

- `finte_disk_file_open(path, flags, &handle)` with READ, WRITE, CREATE and
  TRUNC flags;
- the handle carries READ/WRITE rights in its capability;
- `FINTE_VERB_FILE_READ` and `FINTE_VERB_FILE_WRITE` check the cap before
  touching the filesystem;
- the shell opens disk files, installs a cap in its flow, reads/writes through
  the verbs, then drops the cap and closes the handle.

A read-only cap cannot write even if the underlying file is writable. A write
cap cannot escape the mounted path stored in the handle.

### Host tools

`tools/mklfc1.py` builds a writable v4 image from a host directory:

```bash
python3 tools/mklfc1.py --source rootfs/ --out lfc1.img \
    --label FINTE_LFC1 --size 8388608 --list
```

The host simulator can inspect and mutate an image directly:

```bash
./build/finte disk build/lfc1.img list
./build/finte disk build/lfc1.img ls hd0
./build/finte disk build/lfc1.img cat hd0 hello.txt
./build/finte disk build/lfc1.img info hd0
./build/finte disk build/lfc1.img write hd0 notes.txt "hello"
./build/finte disk build/lfc1.img put hd0 local.bin remote.bin
./build/finte disk build/lfc1.img mkdir hd0 docs
./build/finte disk build/lfc1.img rm hd0 notes.txt
./build/finte disk build/lfc1.img sync hd0
```

Backslashes in paths are normalized to `/`. A partition argument may be
`hd0p1` or simply `1`.

## Tests

```bash
make disk-test             # host: build three partitions, read all
make qemu-disk-test        # BIOS/ATA + MBR + lfc1/ext4/NTFS
make qemu-uefi-disk-test   # UEFI/AHCI + MBR + lfc1/ext4/NTFS
make arm64-disk-test       # arm64 virtio-mmio legacy + modern, three filesystems
make arm64-uefi-disk-test  # arm64 UEFI ISO + virtio-mmio test disk
make journal-test          # lfc1 commit replay, data redo, torn records, reuse
make ext4-write-test       # ext4 writes followed by e2fsck -fn
make fat-test              # FAT32 writes followed by fsck.fat -n
make net-test              # PCI NIC, DHCP, ARP and TCP/UDP against host peers
```

Writable lfc1 is exercised by the shell tests: create, write, mkdir, cp, sync,
umount, remount and read back. Native AHCI and polled NVMe expose storage after
the UEFI loader exits boot services; `make nvme-test` mounts lfc1 from a QEMU
NVMe namespace.

The Windows GUI launcher can attach the same test disk:

```powershell
.\run-gui.ps1 -Mode uefi -TestDisk
```

`tools/mkdisk_test.py` creates a 64 MiB MBR image with lfc1, ext4 and NTFS
partitions and deterministic file contents. A GPT image can be made with
`sgdisk`; GPT parsing is exercised by the same host path.

## Limits and next steps

- The bounded in-memory `ramfs` backend backs the kernel-boot `/tmp` view used
  by the user-space filesystem service for scoped writable namespace tests; it
  supports files/directories up to 64 KiB/file and 192 KiB total, with data
  pages freed on truncate/unlink/unmount and no persistence across reboot.
- **lfc1**, **ext4** and **FAT32** are writable; **NTFS** is writable for
  files (resident or multiple allocated runs) and directories, but does not
  allocate new index blocks or rename/unlink directories.
- lfc1 has a two-slot superblock journal and a one-extent data redo record,
  but no permissions, timestamps, hard links or symlinks. Sync is atomic at the
  superblock; an interrupted sync leaves the previous tree unless a complete
  newer journal record exists.
- Incremental sync rewrites only dirty files and their directory blobs. A file
  has one contiguous extent, so a write needs a free run of the new size plus
  room for the old copy until the commit. Allocation failure returns
  `FINTE_ERR_NOMEM` and the previous tree stays valid. There is no in-kernel
  defragmentation, trim/discard, or partial-extent update; use
  `lfc1ck.py --compact` to repack an image.
- NVMe is available through the UEFI polled single-queue driver (512-byte
  logical namespaces). USB mass storage is available through the UEFI xHCI
  bulk-only driver on USB2 ports. BIOS has ATA PIO only.
- The arm64 virtio-mmio driver is polled, uses one queue and assumes QEMU's
  coherent DMA; there is no block IRQ or generic DMA framework yet.
- The mount table is prefix-based; there is no VFS inode cache, page cache or
  concurrent writer protocol.
- NTFS attribute lists and ext4 journal replay/transactions are not
  implemented. ext4 writes are capped at 4 MiB, use at most four inline
  extents, and refuse indexed directories and extent trees. FAT32 writes
  support 8.3 names and same-directory renames; long-name creation, exFAT and
  FAT12/16 are not implemented.

Adding a new read-only filesystem means implementing `fdfs_ops_t` from
`src/core/fs_internal.h`, adding it to the probe list in `src/core/disk.c`, and adding a
format builder/test fixture.
