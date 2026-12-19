#!/usr/bin/env python3
"""Read-only forensic inspector for VCS .DIR archive files.

The tool is read-only. The supplied VCS x64 executable confirms 0x20-byte
directory records and a filename field beginning at byte offset 0x08. The
remaining field semantics and the matching .DIR/.IMG payload still require
inspection of the actual archive pair. The tool never writes to game files.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
from pathlib import Path
from typing import Any


KNOWN_PREFIXES = (b"VER1", b"VER2")


def printable_ascii(data: bytes) -> str:
    return "".join(chr(value) if 32 <= value < 127 else "." for value in data)


def inspect_directory(path: Path, record_size: int | None = None,
                      candidate_v1: bool = False, limit: int = 32) -> dict[str, Any]:
    data = path.read_bytes()
    if record_size is not None and record_size <= 0:
        raise ValueError("record size must be positive")
    if limit < 0:
        raise ValueError("record limit cannot be negative")

    prefix = data[:16]
    result: dict[str, Any] = {
        "file": str(path),
        "size_bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
        "header_hex_first_16": prefix.hex(" "),
        "header_ascii_first_16": printable_ascii(prefix),
        "known_version_prefix": next(
            (value.decode("ascii") for value in KNOWN_PREFIXES if data.startswith(value)),
            None,
        ),
        "record_size_requested": record_size,
        "candidate_v1_layout_enabled": candidate_v1,
        "records": [],
    }

    if record_size is None:
        candidates = [size for size in (32, 36, 40) if len(data) and len(data) % size == 0]
        result["divisible_record_size_candidates"] = candidates
        result["record_count"] = None
        result["trailing_bytes"] = None
        result["note"] = (
            "No record layout was selected. The VCS x64 executable verifies 0x20-byte "
            "records, but the actual .DIR payload still needs inspection. "
            "Re-run with --record-size 32 --candidate-v1 to display the "
            "executable-verified field layout."
        )
        return result

    count, trailing = divmod(len(data), record_size)
    result["divisible_record_size_candidates"] = [
        size for size in (32, 36, 40) if len(data) and len(data) % size == 0
    ]
    result["record_count"] = count
    result["trailing_bytes"] = trailing

    for index in range(min(count, limit)):
        start = index * record_size
        record = data[start:start + record_size]
        item: dict[str, Any] = {
            "index": index,
            "file_offset": start,
            "raw_hex": record.hex(" "),
            "raw_ascii": printable_ascii(record),
        }
        if candidate_v1:
            if record_size != 32:
                raise ValueError("--candidate-v1 requires --record-size 32")
            name_field = record[8:32]
            name = name_field.split(b"\0", 1)[0]
            item["candidate_fields"] = {
                "offset_blocks_u32_at_0": struct.unpack_from("<I", record, 0)[0],
                "size_blocks_u16_at_4": struct.unpack_from("<H", record, 4)[0],
                "compressed_size_blocks_u16_at_6": struct.unpack_from("<H", record, 6)[0],
                "name_bytes_8_to_31_hex": name_field.hex(" "),
                "name_ascii_preview": printable_ascii(name),
            }
        result["records"].append(item)

    result["note"] = (
        "The 0x20-byte record size and filename offset 0x08 are verified against "
        "the supplied VCS x64 executable. The two 16-bit size fields and "
        "their exact semantics still need confirmation against the matching "
        ".DIR/.IMG pair."
    )
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="path to a VCS .DIR file")
    parser.add_argument("--record-size", type=int,
                        help="explicit record size to display (does not validate format)")
    parser.add_argument("--candidate-v1", action="store_true",
                        help="show the executable-verified 32-byte record layout and candidate size fields")
    parser.add_argument("--limit", type=int, default=32,
                        help="maximum records to print (default: 32; 0 prints none)")
    args = parser.parse_args()
    if args.candidate_v1 and args.record_size is None:
        parser.error("--candidate-v1 requires --record-size 32")
    try:
        report = inspect_directory(args.directory, args.record_size,
                                   args.candidate_v1, args.limit)
    except (OSError, ValueError) as error:
        parser.exit(2, f"error: {error}\n")
    print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
