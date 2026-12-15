#!/usr/bin/env python3
"""Check (and optionally compact) an lfc1 filesystem image."""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mklfc1

SECTOR = 512
MAGIC = 0x3143464C
DIR_MAGIC = 0x3144524C


def rd32(b, off):
    return struct.unpack_from("<I", b, off)[0]


def fnv1a(buf):
    h = 2166136261
    for c in buf:
        h ^= c
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def parse_dir(img, start, size, depth, ranges, errors, version):
    if depth > 24:
        errors.append("directory nesting too deep")
        return None
    if size < 16 or size > mklfc1.DIR_MAX:
        errors.append(f"bad directory size {size}")
        return None
    off = start * SECTOR
    if off + size > len(img):
        errors.append("directory outside image")
        return None
    blob = bytes(img[off:off + size])
    if rd32(blob, 0) != DIR_MAGIC:
        errors.append(f"bad directory magic at sector {start}")
        return None
    count = rd32(blob, 4)
    names_off = rd32(blob, 8)
    esize = 32 if version >= 5 else 16
    entries_end = 16 + count * esize
    if entries_end > size or names_off < entries_end or names_off > size:
        errors.append(f"bad directory header at sector {start}")
        return None
    dsectors = (size + SECTOR - 1) // SECTOR
    ranges.append((start, start + ((dsectors + 7) // 8) * 8, "directory"))
    children = []
    names = []
    for i in range(count):
        eoff = 16 + i * esize
        name_off, fstart, fsize = struct.unpack_from("<III", blob, eoff)
        flags = blob[eoff + 12]
        nlen = blob[eoff + 13]
        mode = 0
        uid = 0
        gid = 0
        mtime = 0
        if version >= 5:
            mode = struct.unpack_from("<H", blob, eoff + 16)[0]
            uid, gid, mtime = struct.unpack_from("<III", blob, eoff + 20)
        if nlen == 0 or names_off + name_off + nlen > size:
            errors.append(f"bad name in directory at sector {start}")
            return None
        name = blob[names_off + name_off:names_off + name_off + nlen].decode(
            "utf-8", "replace")
        names.append(name)
        is_dir = bool(flags & 1)
        if mode == 0:
            mode = 0o755 if is_dir else 0o644
        if fsize and fstart + (fsize + SECTOR - 1) // SECTOR > len(img) // SECTOR:
            errors.append(f"extent outside image: {name}")
        if is_dir:
            child = parse_dir(img, fstart, fsize, depth + 1, ranges, errors,
                              version)
            if child is None:
                return None
            ent = mklfc1.Entry(name.encode(), True, child.size, child=child,
                               mode=mode, uid=uid, gid=gid, mtime=mtime)
        else:
            if fsize:
                fsectors = (fsize + SECTOR - 1) // SECTOR
                ranges.append((fstart, fstart + ((fsectors + 7) // 8) * 8,
                               name))
            data = bytes(img[fstart * SECTOR:fstart * SECTOR + fsize])
            ent = mklfc1.Entry(name.encode(), False, fsize, data=data,
                               mode=mode, uid=uid, gid=gid, mtime=mtime)
        children.append(ent)
    if names != sorted(names):
        errors.append(f"directory not sorted at sector {start}")
    d = mklfc1.Dir(children)
    d.size = size
    return d


def find_entry(root, path):
    parts = [p for p in path.split("/") if p]
    cur = root
    for part in parts:
        nxt = None
        for child in cur.entries:
            name = child.name.decode("utf-8", "replace")
            if name == part:
                nxt = child
                break
        if nxt is None:
            return None
        cur = nxt
    return cur


def check_ranges(ranges, errors):
    ranges = sorted(ranges)
    for (a_start, a_end, a_name), (b_start, b_end, b_name) in zip(
            ranges, ranges[1:]):
        if a_start < a_end and b_start < a_end and b_start >= a_start:
            errors.append(f"overlap: {a_name} and {b_name}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("image")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--compact", metavar="OUT",
                    help="write a compacted copy to OUT")
    ap.add_argument("--cat", metavar="PATH",
                    help="write a file's bytes to stdout")
    args = ap.parse_args()

    with open(args.image, "rb") as f:
        img = bytearray(f.read())
    errors = []
    if len(img) < SECTOR:
        print("lfc1ck: image too small")
        return 1
    sb = bytes(img[:SECTOR])
    if rd32(sb, 0) != MAGIC:
        print("lfc1ck: bad magic")
        return 1
    version, flags = struct.unpack_from("<HH", sb, 4)
    if version not in (1, 2, 3, 4, 5):
        errors.append(f"unsupported version {version}")
    if flags & 1 and fnv1a(sb[:508]) != rd32(sb, 508):
        errors.append("bad superblock checksum")
    total = rd32(sb, 12)
    root_start = rd32(sb, 16)
    root_size = rd32(sb, 20)
    next_free = rd32(sb, 84)
    generation = rd32(sb, 88)
    journal_start = rd32(sb, 96)
    journal_sectors = rd32(sb, 100)
    journal_flags = rd32(sb, 108)
    max_data = rd32(sb, 112)
    label = sb[28:60].split(b"\0", 1)[0]
    uuid = sb[60:76]
    if total > len(img) // SECTOR:
        errors.append("filesystem is larger than the image")
    if journal_start:
        if journal_sectors < 4 or journal_start + journal_sectors > total:
            errors.append("bad lfc1 journal extent")
        elif journal_start * SECTOR < 16 * 1024:
            errors.append("lfc1 journal overlaps metadata")
    if version >= 3:
        payload = max(0, journal_sectors - 5) * SECTOR
        if not journal_flags & 1:
            errors.append("lfc1 v3 data journal flag is missing")
        if journal_sectors < 6:
            errors.append("lfc1 v3 journal is too small")
        if max_data < 64 * 1024 or max_data > mklfc1.MAX_DATA:
            errors.append(f"bad lfc1 extent limit {max_data}")
        if max_data > payload:
            errors.append("lfc1 extent limit exceeds the journal")
    ranges = []
    root = parse_dir(img, root_start, root_size, 0, ranges, errors, version)
    if root is not None:
        used_end = max((b for _, b, _ in ranges), default=0)
        largest = mklfc1.largest_file(root)
        if version >= 2 and next_free < used_end:
            errors.append("next_free points into the live tree")
        if journal_start and used_end > journal_start:
            errors.append("live tree overlaps lfc1 journal")
        if journal_start and next_free > journal_start:
            errors.append("next_free overlaps lfc1 journal")
        if version >= 3 and largest > max_data:
            errors.append(f"file of {largest} bytes exceeds the extent limit")
        check_ranges(ranges, errors)
        if version >= 4:
            cursor = rd32(sb, 24)
            free = 0
            for start, end, _ in sorted(ranges):
                if start > cursor:
                    free += start - cursor
                if end > cursor:
                    cursor = end
            limit = journal_start if journal_start else total
            if cursor < limit:
                free += limit - cursor
            if free != rd32(sb, 92):
                errors.append(
                    f"free sector count {rd32(sb, 92)} != {free}")
            if next_free != used_end:
                errors.append(
                    f"next_free {next_free} != live end {used_end}")
    if version >= 3 and journal_start and journal_start + 5 <= total:
        rec = bytes(img[(journal_start + 4) * SECTOR:
                        (journal_start + 5) * SECTOR])
        if len(rec) == SECTOR and rd32(rec, 0) == 0x314A444C and \
                fnv1a(rec[:508]) == rd32(rec, 508):
            target = rd32(rec, 8)
            size = rd32(rec, 12)
            if size == 0 or target < rd32(sb, 24) or \
                    target * SECTOR + size > journal_start * SECTOR:
                errors.append("lfc1 data journal target is outside the data area")
    if args.cat and root is not None:
        ent = find_entry(root, args.cat)
        if ent is None or ent.is_dir:
            print(f"lfc1ck: no such file: {args.cat}", file=sys.stderr)
            return 1
        sys.stdout.buffer.write(ent.data)
        return 1 if errors else 0
    if args.list and root is not None:
        mklfc1.print_tree(root)
    if errors:
        print(f"lfc1ck: {len(errors)} problem(s)")
        for e in errors:
            print("  " + e)
        return 1
    extra = f" max_data={max_data} gen={generation}" if version >= 3 else ""
    print(f"lfc1ck: OK  version={version} label={label.decode('utf-8','replace')} "
          f"files={len(ranges)} size={len(img)} next_free={next_free}{extra}")
    if args.compact:
        generation = rd32(sb, 88) + 1
        size, nf = mklfc1.pack_image(root, args.compact, label, len(img),
                                     uuid, generation)
        print(f"lfc1ck: compacted -> {args.compact} ({size} bytes, "
              f"next free {nf})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
