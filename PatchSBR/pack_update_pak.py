#!/usr/bin/env python3
"""Pack / unpack / list tool for Moonstone MTS .pak archives (update.pak / data.pak).

Verified against Gift (gift.exe 0x40be10, 0x40bfad, 0x40c093, 0x429d5a):
  - gift.exe automatically opens `update.pak` at startup and searches it before `data.pak`.
  - Uncompressed archive format:
      * Slot 0 (64 bytes): b"DATA$TOP" + zero pad (48 B), u32(0), u32(0), u32(num_files + 1), u32(0)
      * Slots 1..N (64 bytes each):
          - [0..48]  relative path with `\\` (CP932/ASCII, max 47 bytes + NUL)
          - [48..52] data offset relative to end of table ((num_files + 1) * 64)
          - [52..56] duplicate data offset
          - [56..60] file size in bytes (must be > 0)
          - [60..64] 0
      * Payload: raw concatenated file bytes starting at offset (num_files + 1) * 64.
"""

from __future__ import annotations

import argparse
import os
import struct
import sys
from pathlib import Path

RECORD_SIZE = 64
NAME_SIZE = 48
MAGIC = b"DATA$TOP"
SKIP_FILENAMES = {"_mts_order.txt", "thumbs.db", "desktop.ini", ".ds_store"}


def pack_dirs(src_dirs: list[Path], out_pak: Path) -> int:
    # Later directories override earlier ones on identical relative paths
    merged: dict[str, tuple[Path, int]] = {}
    used_dirs = 0
    for src_dir in src_dirs:
        if not src_dir.is_dir():
            print(f"[i] Skipping missing directory: {src_dir}")
            continue
        used_dirs += 1
        for root, dirs, files in os.walk(src_dir):
            dirs.sort()
            files.sort()
            for fname in files:
                if fname.lower() in SKIP_FILENAMES:
                    continue
                full_path = Path(root) / fname
                rel_path = full_path.relative_to(src_dir).as_posix().replace("/", "\\")
                size = full_path.stat().st_size
                if size == 0:
                    print(f"[WARN] Skipping empty file (engine ignores 0-byte pak entries): {rel_path}")
                    continue
                key = rel_path.lower()
                try:
                    encoded = key.encode("cp932")
                except UnicodeEncodeError as exc:
                    print(f"[ERROR] Cannot encode path as CP932: {rel_path} ({exc})", file=sys.stderr)
                    return 1
                if len(encoded) >= NAME_SIZE:
                    print(
                        f"[ERROR] Path too long ({len(encoded)} bytes, max {NAME_SIZE - 1}): {rel_path}",
                        file=sys.stderr,
                    )
                    return 1
                merged[key] = (full_path, size)

    if used_dirs == 0 or not merged:
        print(f"[ERROR] No non-empty files found in {src_dirs}", file=sys.stderr)
        return 1

    entries = sorted(merged.items(), key=lambda kv: kv[0])
    n_slots = len(entries) + 1
    out_pak.parent.mkdir(parents=True, exist_ok=True)

    with out_pak.open("wb") as f:
        # Slot 0: header
        hdr_name = MAGIC.ljust(NAME_SIZE, b"\x00")
        f.write(hdr_name)
        f.write(struct.pack("<IIII", 0, 0, n_slots, 0))

        # Slots 1..N: file table
        offset = 0
        for key, (_, size) in entries:
            name_bytes = key.encode("cp932").ljust(NAME_SIZE, b"\x00")
            f.write(name_bytes)
            f.write(struct.pack("<IIII", offset, offset, size, 0))
            offset += size

        # Raw payloads
        for _, (full_path, _) in entries:
            f.write(full_path.read_bytes())

    total_size = out_pak.stat().st_size
    print(f"[OK] Packed {len(entries)} file(s) into {out_pak} ({total_size:,} bytes)")
    return 0


def read_index(pak_path: Path) -> tuple[int, list[tuple[str, int, int]]]:
    with pak_path.open("rb") as f:
        slot0 = f.read(RECORD_SIZE)
        if len(slot0) < RECORD_SIZE:
            raise ValueError("File too small to be a valid .pak archive")
        n_slots = struct.unpack_from("<I", slot0, 56)[0]
        if n_slots < 1:
            raise ValueError(f"Invalid slot count: {n_slots}")
        table_end = n_slots * RECORD_SIZE
        items: list[tuple[str, int, int]] = []
        for _ in range(1, n_slots):
            rec = f.read(RECORD_SIZE)
            if len(rec) < RECORD_SIZE:
                break
            raw_name = rec[:NAME_SIZE].split(b"\x00", 1)[0]
            name = raw_name.decode("cp932", errors="replace")
            off, _, size, _ = struct.unpack_from("<IIII", rec, NAME_SIZE)
            if name and size > 0:
                items.append((name, table_end + off, size))
    return table_end, items


def list_pak(pak_path: Path, filter_sub: str | None) -> int:
    _, items = read_index(pak_path)
    shown = 0
    for name, abs_off, size in items:
        if filter_sub and filter_sub.lower() not in name.lower():
            continue
        print(f"{size:>10}  0x{abs_off:08x}  {name}")
        shown += 1
    print(f"Total: {shown} / {len(items)} file(s)")
    return 0


def unpack_pak(pak_path: Path, out_dir: Path, filter_sub: str | None) -> int:
    _, items = read_index(pak_path)
    out_dir.mkdir(parents=True, exist_ok=True)
    count = 0
    with pak_path.open("rb") as f:
        for name, abs_off, size in items:
            if filter_sub and filter_sub.lower() not in name.lower():
                continue
            target = out_dir / Path(*name.replace("\\", "/").split("/"))
            target.parent.mkdir(parents=True, exist_ok=True)
            f.seek(abs_off)
            target.write_bytes(f.read(size))
            count += 1
    print(f"[OK] Unpacked {count} file(s) from {pak_path} -> {out_dir}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Pack/unpack Moonstone MTS graphics patch archive (update.pak)."
    )
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_pack = sub.add_parser("pack", help="Pack one or more directories into update.pak")
    p_pack.add_argument("src_dir", type=Path, help="Primary input directory")
    p_pack.add_argument("out_pak", type=Path, help="Output .pak path (e.g. ..\\update.pak)")
    p_pack.add_argument(
        "--merge",
        type=Path,
        action="append",
        default=[],
        help="Additional directories to merge into the same .pak (missing dirs are skipped)",
    )

    p_list = sub.add_parser("list", help="List files inside a .pak archive")
    p_list.add_argument("pak", type=Path, help="Path to .pak archive")
    p_list.add_argument("--filter", default=None, help="Case-insensitive substring filter")

    p_unpack = sub.add_parser("unpack", help="Unpack files from a .pak archive")
    p_unpack.add_argument("pak", type=Path, help="Path to .pak archive")
    p_unpack.add_argument("out_dir", type=Path, help="Destination directory")
    p_unpack.add_argument("--filter", default=None, help="Case-insensitive substring filter")

    args = parser.parse_args()
    if args.cmd == "pack":
        return pack_dirs([args.src_dir, *args.merge], args.out_pak)
    if args.cmd == "list":
        return list_pak(args.pak, args.filter)
    if args.cmd == "unpack":
        return unpack_pak(args.pak, args.out_dir, args.filter)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
