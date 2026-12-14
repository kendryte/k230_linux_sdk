#!/usr/bin/env python3
"""Wrap an already-built flat flash image (e.g. sysimage-nand.img) into a
.kdimg container so it can be burned with the K230 USB-boot flashing tools
(k230_flash / k230_flash_py / K230BurningTool) instead of tftp + mtd/sf.

This does not change the image layout or boot flow at all: the wrapped
regions are copied byte-for-byte from the raw image, and our u-boot still
boots from the same fixed offsets as before. The kdimg container only gives
the host-side flashing tool a self-describing file to write over USB.

The on-disk format below (header + partition table + content blobs) was
reverse engineered by reading the open "genimage_py" packaging tool used by
a sibling Kendryte/Canaan K230 SDK; it is not derived from this repository.
"""

import argparse
import hashlib
import os
import re
import struct
import tempfile
import zlib

KD_IMG_HDR_MAGIC = 0x27CB8F93
KD_PART_MAGIC = 0x91DF6DA4

KD_HEADER_ALIGN = 512
KD_PART_ENTRY_ALIGN = 256
KD_CONTENT_START_OFFSET = 64 * 1024
KD_CONTENT_ALIGN = 4096

HDR_FMT = "<IIIIII32s32s64s"
PART_FMT = "<IIIIIIQII32s32s"

COPY_CHUNK = 4 * 1024 * 1024


def _fixed_str(value, length):
    return value.encode("utf-8")[: length - 1].ljust(length, b"\x00")


def _pack_header(magic, crc32, flag, version, part_tbl_num, part_tbl_crc32,
                  image_info, chip_info, board_info):
    data = struct.pack(
        HDR_FMT, magic, crc32, flag, version, part_tbl_num, part_tbl_crc32,
        _fixed_str(image_info, 32), _fixed_str(chip_info, 32), _fixed_str(board_info, 64),
    )
    return data.ljust(KD_HEADER_ALIGN, b"\x00")


def _pack_part(offset, size, max_size, flag,
               content_offset, content_size, content_sha256, name):
    data = struct.pack(
        PART_FMT, KD_PART_MAGIC, offset, size, 0, max_size, 0,
        flag, content_offset, content_size, content_sha256, _fixed_str(name, 32),
    )
    return data.ljust(KD_PART_ENTRY_ALIGN, b"\x00")


def _parse_size(text):
    m = re.match(r"^(0[xX][0-9a-fA-F]+|\d+)([KkMmGg]?)$", text)
    if not m:
        raise ValueError(f"cannot parse size/offset: {text!r}")
    value = int(m.group(1), 0)
    multiplier = {"": 1, "k": 1024, "m": 1024 ** 2, "g": 1024 ** 3}[m.group(2).lower()]
    return value * multiplier


_BLOCK_OPEN_RE = re.compile(r'^(\w+)\s+("[^"]*"|\S+)\s*\{\s*\}?\s*$')
_KEY_VALUE_RE = re.compile(r'^(\w+)\s*=\s*("[^"]*"|\S+)\s*$')


def parse_genimage_partitions(cfg_path, image_name):
    """Pull (name, offset, size) for the "partition NAME { offset=.. size=.. }"
    blocks directly nested in "image <image_name> { ... }" in a genimage.cfg.

    Only handles the plain, one-directive-per-line style this repo's
    genimage*.cfg files are written in, not the full genimage/libconfuse
    grammar (quoting, multi-statement lines, etc).
    """
    with open(cfg_path) as f:
        lines = f.readlines()

    stack = []  # list of (kind, name)
    current = None  # dict being filled for the open "partition" block, if any
    results = []

    for raw_line in lines:
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue

        if line == "}":
            if stack:
                kind, name = stack.pop()
                if kind == "partition" and current is not None:
                    if "offset" in current and "size" in current:
                        results.append((name, current["offset"], current["size"]))
                    current = None
            continue

        m = _BLOCK_OPEN_RE.match(line)
        if m:
            if line.endswith("{}"):
                continue  # empty body on the same line, e.g. "flash  {}"
            kind, name = m.group(1), m.group(2).strip('"')
            stack.append((kind, name))
            if kind == "partition" and len(stack) == 2 and stack[0] == ("image", image_name):
                current = {}
            continue

        kv = _KEY_VALUE_RE.match(line)
        if kv and current is not None and stack and stack[-1][0] == "partition":
            key, value = kv.group(1), kv.group(2).strip('"')
            if key in ("offset", "size"):
                current[key] = _parse_size(value)

    return results


def gen_kdimg(raw_path, out_path, regions, image_info, chip_info, board_info):
    """regions: list of (name, offset, size, flag)"""
    raw_size = os.path.getsize(raw_path)
    for name, offset, size, _flag in regions:
        if offset < 0 or size <= 0 or offset + size > raw_size:
            raise ValueError(f"region {name!r} ({offset}+{size}) exceeds raw image size {raw_size}")

    out_dir = os.path.dirname(os.path.abspath(out_path)) or "."
    fd, tmp_path = tempfile.mkstemp(dir=out_dir, prefix=".kdimg-")
    try:
        with os.fdopen(fd, "wb") as out, open(raw_path, "rb") as raw:
            part_entries = []
            write_offset = KD_CONTENT_START_OFFSET

            for name, offset, size, flag in regions:
                digest = hashlib.sha256()
                raw.seek(offset)
                out.seek(write_offset)
                remaining = size
                while remaining:
                    chunk = raw.read(min(remaining, COPY_CHUNK))
                    if not chunk:
                        raise ValueError(f"truncated read for region {name!r}")
                    out.write(chunk)
                    digest.update(chunk)
                    remaining -= len(chunk)

                part_entries.append(_pack_part(
                    offset=offset, size=size, max_size=size, flag=flag,
                    content_offset=write_offset, content_size=size,
                    content_sha256=digest.digest(), name=name,
                ))

                write_offset += ((size + KD_CONTENT_ALIGN - 1) // KD_CONTENT_ALIGN) * KD_CONTENT_ALIGN

            part_table = b"".join(part_entries)
            if KD_HEADER_ALIGN + len(part_table) > KD_CONTENT_START_OFFSET:
                raise ValueError("too many partitions for the kdimg header region")

            part_tbl_crc32 = zlib.crc32(part_table) & 0xFFFFFFFF
            header = _pack_header(KD_IMG_HDR_MAGIC, 0, 0, 2, len(part_entries),
                                   part_tbl_crc32, image_info, chip_info, board_info)
            header_crc32 = zlib.crc32(header) & 0xFFFFFFFF
            header = _pack_header(KD_IMG_HDR_MAGIC, header_crc32, 0, 2, len(part_entries),
                                   part_tbl_crc32, image_info, chip_info, board_info)

            out.seek(0)
            out.write(header)
            out.write(part_table)
            out.truncate(write_offset)

        os.chmod(tmp_path, 0o644)
        os.replace(tmp_path, out_path)
    except BaseException:
        os.unlink(tmp_path)
        raise

    print(f"gen_kdimg: wrote {out_path} ({os.path.getsize(out_path)} bytes, "
          f"{len(regions)} partition(s))")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--raw-image", required=True, help="already-built flat flash image")
    parser.add_argument("--out", required=True, help="output .kdimg path")
    parser.add_argument("--image-info", default="v1.0.0")
    parser.add_argument("--chip-info", default="K230")
    parser.add_argument("--board-info", required=True)
    parser.add_argument("--genimage-cfg", required=True, help="genimage.cfg to read partitions from")
    parser.add_argument("--image-name", required=True, help="the \"image NAME { ... }\" block to read")
    args = parser.parse_args()

    parts = parse_genimage_partitions(args.genimage_cfg, args.image_name)
    if not parts:
        parser.error(f"no partitions found for image {args.image_name!r} in {args.genimage_cfg}")
    regions = [(name, offset, size, 0) for name, offset, size in parts]

    gen_kdimg(args.raw_image, args.out, regions, args.image_info, args.chip_info, args.board_info)


if __name__ == "__main__":
    main()
