#!/usr/bin/env python3
"""Build a distributable UzePOKEY database from Atari SAP files.

The native converter executes supported SAP type B/C 6502 players and records
dual-POKEY register writes. Python handles ASMA discovery, SAP TIME metadata,
parallel capture, and LIDX/USDC packing. Type D digitized audio and type S
SoftSynth files are skipped in this first implementation.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from dataclasses import dataclass, asdict, replace
from pathlib import Path
from typing import Iterable

SCRIPT_DIR = Path(__file__).resolve().parent
PROJECT_ROOT = SCRIPT_DIR.parent
CONVERTER_DIR = SCRIPT_DIR / "host-converter"
CONVERTER = CONVERTER_DIR / "uzepokey_capture"
BUILD_LIDX = SCRIPT_DIR / "build_lidx.py"
DEFAULT_OVERRIDE_SONGLENGTHS = SCRIPT_DIR / "Songlengths.override.md5"

LIDX_HEADER = struct.Struct("<4sBBHIIIIIIIIII16s")
UZSD_HEADER_SIZE = 56
UZSD_VERSION_V3 = 3
USDC_HEADER_SIZE = 64
USDC_ENTRY_SIZE = 128
DEFAULT_BLOCK_SHIFT = 12
DEFAULT_DIR_ENTRIES = 1024
DEFAULT_SPI_BANKS = 64
SPI_BANK_SIZE = 65536
LINE_RE = re.compile(r"^([0-9a-fA-F]{32})=(.*)$")
SIZE_RE = re.compile(r"(?i)^(\d+)([KMG]i?B?|B)?$")

UZSD_FLAG_TRUNCATED = 0x01
UZSD_FLAG_EVENT_OVERFLOW = 0x02
UZSD_FLAG_CAPACITY = 0x04


@dataclass(frozen=True)
class SapInfo:
    path: Path
    filename: str
    digest_hex: str
    songs: int
    title: str
    author: str
    released: str
    lengths_ms: tuple[int, ...]
    length_source: str


@dataclass(frozen=True)
class StreamInfo:
    sap_path: Path
    filename: str
    digest_hex: str
    songs: int
    title: str
    author: str
    released: str
    subtune: int
    requested_ms: int
    actual_ms: int
    tick_hz: int
    flags: int
    clock_hz: int
    total_ticks: int
    data_size: int
    stream_path: Path
    stream_size: int
    raw_stream_size: int
    length_source: str
    spi_banks: int


def align_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) & ~(alignment - 1)


def parse_size(text: str) -> int:
    value = text.strip()
    if value.lower() == "auto":
        return -1
    match = SIZE_RE.fullmatch(value)
    if not match:
        raise argparse.ArgumentTypeError(f"invalid size: {text}")
    number = int(match.group(1))
    suffix = (match.group(2) or "").upper()
    multipliers = {
        "": 1,
        "B": 1,
        "K": 1024,
        "KB": 1024,
        "KIB": 1024,
        "M": 1024 * 1024,
        "MB": 1024 * 1024,
        "MIB": 1024 * 1024,
        "G": 1024 * 1024 * 1024,
        "GB": 1024 * 1024 * 1024,
        "GIB": 1024 * 1024 * 1024,
    }
    return number * multipliers[suffix]


def parse_time_ms(token: str) -> int:
    token = token.strip()
    if not token:
        raise ValueError("empty duration")
    main, dot, fraction = token.partition(".")
    parts = main.split(":")
    if len(parts) == 2:
        seconds = int(parts[0]) * 60 + int(parts[1])
    elif len(parts) == 3:
        seconds = (int(parts[0]) * 60 + int(parts[1])) * 60 + int(parts[2])
    else:
        raise ValueError(f"bad duration: {token}")
    millis = int((fraction + "000")[:3]) if dot else 0
    value = seconds * 1000 + millis
    if value <= 0 or value > 0xFFFFFF:
        raise ValueError(f"duration outside UzePOKEY 24-bit range: {token}")
    return value


def format_time_ms(value: int) -> str:
    seconds, millis = divmod(value, 1000)
    minutes, seconds = divmod(seconds, 60)
    hours, minutes = divmod(minutes, 60)
    if hours:
        base = f"{hours}:{minutes:02d}:{seconds:02d}"
    else:
        base = f"{minutes}:{seconds:02d}"
    return f"{base}.{millis:03d}" if millis else base


def parse_songlengths(path: Path) -> tuple[dict[str, list[int]], list[str]]:
    records: dict[str, list[int]] = {}
    passthrough: list[str] = []
    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        match = LINE_RE.match(raw.strip())
        if match:
            records[match.group(1).lower()] = [
                parse_time_ms(token) for token in match.group(2).split()
            ]
        else:
            passthrough.append(raw)
    return records, passthrough


def sap_header_lines(data: bytes) -> list[str]:
    marker = data.find(b"\xff\xff")
    if marker < 0:
        raise ValueError("SAP file has no Atari executable marker")
    text = data[:marker].decode("latin1", errors="replace")
    lines = [line.strip() for line in text.replace("\r", "\n").split("\n") if line.strip()]
    if not lines or lines[0] != "SAP":
        raise ValueError("not a SAP file")
    return lines


def sap_field(lines: list[str], name: str, fallback: str = "") -> str:
    prefix = name + " "
    for line in lines:
        if line.startswith(prefix):
            value = line[len(prefix):].strip()
            if len(value) >= 2 and value[0] == '"' and value[-1] == '"':
                value = value[1:-1]
            return value.strip() or fallback
    return fallback


def inspect_sap(
    path: Path,
    override_lengths: dict[str, list[int]],
    default_ms: int | None,
) -> SapInfo | None:
    data = path.read_bytes()
    try:
        lines = sap_header_lines(data)
    except ValueError as exc:
        raise ValueError(f"{path}: {exc}") from exc
    sap_type = sap_field(lines, "TYPE").upper()
    if sap_type not in ("B", "C"):
        if sap_type in ("D", "S"):
            return None
        raise ValueError(f"{path}: invalid or missing SAP TYPE")
    songs_text = sap_field(lines, "SONGS", "1")
    try:
        songs = max(1, int(songs_text, 10))
    except ValueError as exc:
        raise ValueError(f"{path}: invalid SONGS value {songs_text!r}") from exc
    digest_hex = hashlib.md5(data).hexdigest()
    header_times: list[int] = []
    for line in lines:
        if line.startswith("TIME "):
            token = line[5:].split()[0]
            try:
                value = parse_time_ms(token)
            except ValueError:
                value = 0
            if value > 0:
                header_times.append(value)
    override = override_lengths.get(digest_hex, [])
    selected: list[int] = []
    sources: list[str] = []
    for subtune in range(songs):
        if subtune < len(override):
            selected.append(override[subtune])
            sources.append("Songlengths.override.md5")
        elif subtune < len(header_times):
            selected.append(header_times[subtune])
            sources.append("SAP TIME")
        elif default_ms is not None:
            selected.append(default_ms)
            sources.append("default")
        else:
            raise ValueError(
                f"{path}: no TIME for subtune {subtune + 1}; add an override or supply --default-length"
            )
    unique_sources = list(dict.fromkeys(sources))
    source = unique_sources[0] if len(unique_sources) == 1 else "+".join(unique_sources)
    return SapInfo(
        path=path.resolve(),
        filename=path.name,
        digest_hex=digest_hex,
        songs=songs,
        title=sap_field(lines, "NAME", path.stem),
        author=sap_field(lines, "AUTHOR"),
        released=sap_field(lines, "DATE"),
        lengths_ms=tuple(selected),
        length_source=source,
    )


def discover_saps(inputs: Iterable[Path], recursive: bool) -> list[Path]:
    found: list[Path] = []
    for item in inputs:
        item = item.expanduser()
        if item.is_file():
            if item.suffix.lower() == ".sap":
                found.append(item)
            else:
                raise ValueError(f"not a .sap file: {item}")
        elif item.is_dir():
            iterator = item.rglob("*") if recursive else item.glob("*")
            found.extend(path for path in iterator if path.is_file() and path.suffix.lower() == ".sap")
        else:
            raise ValueError(f"input does not exist: {item}")
    unique: dict[Path, Path] = {}
    for path in found:
        unique[path.resolve()] = path.resolve()
    return sorted(unique.values(), key=lambda path: (str(path).lower(), path.name.lower()))

def ensure_converter(rebuild: bool) -> None:
    command = ["make", "-C", str(CONVERTER_DIR)]
    if rebuild:
        subprocess.run(command + ["clean"], check=True)
    subprocess.run(command, check=True)
    if not CONVERTER.is_file():
        raise RuntimeError(f"converter was not created: {CONVERTER}")


def safe_stream_name(info: SapInfo, subtune: int) -> str:
    stem = re.sub(r"[^A-Za-z0-9_.-]+", "_", info.path.stem).strip("._") or "song"
    return f"{stem}_{info.digest_hex[:8]}_sub{subtune + 1:03d}.UZPD"


def parse_stream(path: Path, sap: SapInfo, subtune: int, requested_ms: int, spi_banks: int) -> StreamInfo:
    data = path.read_bytes()
    if len(data) < UZSD_HEADER_SIZE or data[:4] != b"UZPD":
        raise ValueError(f"{path}: invalid UZSD header")
    version, tick_lo, encoded_subtune, packed_flags = data[4:8]
    tick_hz = tick_lo | ((packed_flags >> 3) << 8)
    flags = packed_flags & 0x07
    if version != UZSD_VERSION_V3:
        raise ValueError(f"{path}: unsupported UZSD version {version}")
    if encoded_subtune != subtune:
        raise ValueError(f"{path}: subtune mismatch {encoded_subtune} != {subtune}")
    clock_hz, actual_ms, total_ticks, data_size = struct.unpack_from("<IIII", data, 8)
    if UZSD_HEADER_SIZE + data_size != len(data):
        raise ValueError(
            f"{path}: payload size mismatch {data_size} != {len(data) - UZSD_HEADER_SIZE}"
        )
    return StreamInfo(
        sap_path=sap.path,
        filename=sap.filename,
        digest_hex=sap.digest_hex,
        songs=sap.songs,
        title=sap.title,
        author=sap.author,
        released=sap.released,
        subtune=subtune,
        requested_ms=requested_ms,
        actual_ms=actual_ms,
        tick_hz=tick_hz,
        flags=flags,
        clock_hz=clock_hz,
        total_ticks=total_ticks,
        data_size=data_size,
        stream_path=path,
        stream_size=len(data),
        raw_stream_size=len(data),
        length_source=sap.length_source,
        spi_banks=spi_banks,
    )


def capture_one(task: tuple[SapInfo, int, int, Path, int]) -> StreamInfo:
    sap, subtune, length_ms, output, spi_banks = task
    command = [
        str(CONVERTER), str(sap.path), str(subtune), str(length_ms),
        str(output), str(spi_banks),
    ]
    result = subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if result.returncode != 0:
        detail = (result.stderr or result.stdout).strip()
        raise RuntimeError(
            f"capture failed for {sap.filename} subtune {subtune + 1}/{sap.songs}: {detail}"
        )
    parsed = parse_stream(output, sap, subtune, length_ms, spi_banks)
    return replace(parsed, raw_stream_size=parsed.stream_size)


def crc_zeroed(buffer: bytes | bytearray, offset: int, size: int = 4) -> int:
    copy = bytearray(buffer)
    copy[offset : offset + size] = b"\0" * size
    return zlib.crc32(copy) & 0xFFFFFFFF


def put_cstr(buffer: bytearray, offset: int, size: int, text: str) -> None:
    encoded = text.encode("ascii", errors="replace")[: size - 1]
    buffer[offset : offset + size] = encoded + b"\0" * (size - len(encoded))


def usdc_layout(cache_bytes: int, dir_entries: int, block_shift: int) -> tuple[int, int, int]:
    block_size = 1 << block_shift
    bitmap_offset = USDC_HEADER_SIZE + dir_entries * USDC_ENTRY_SIZE
    total_blocks = max(0, (cache_bytes - align_up(bitmap_offset, block_size)) // block_size)
    while True:
        bitmap_size = (total_blocks + 7) // 8
        data_offset = align_up(bitmap_offset + bitmap_size, block_size)
        new_total = max(0, (cache_bytes - data_offset) // block_size)
        if new_total == total_blocks:
            return data_offset, total_blocks, total_blocks * block_size
        total_blocks = new_total


def automatic_tail_size(data_bytes: int, reserve_bytes: int, dir_entries: int, block_shift: int) -> int:
    required = data_bytes + reserve_bytes
    tail = align_up(USDC_HEADER_SIZE + dir_entries * USDC_ENTRY_SIZE + required + 65536, 512)
    while True:
        _, _, capacity = usdc_layout(tail, dir_entries, block_shift)
        if capacity >= required:
            return tail
        tail = align_up(tail + (required - capacity) + (1 << block_shift), 512)


def write_merged_songlengths(
    source_path: Path,
    source_records: dict[str, list[int]],
    sap_infos: list[SapInfo],
    output: Path,
) -> None:
    overrides = {info.digest_hex: list(info.lengths_ms) for info in sap_infos}
    lines: list[str] = []
    seen: set[str] = set()
    for raw in source_path.read_text(encoding="utf-8", errors="replace").splitlines():
        match = LINE_RE.match(raw.strip())
        if not match:
            lines.append(raw)
            continue
        digest = match.group(1).lower()
        if digest in overrides:
            values = " ".join(format_time_ms(value) for value in overrides[digest])
            lines.append(f"{digest}={values}")
            seen.add(digest)
        else:
            lines.append(raw)
    for digest in sorted(overrides):
        if digest not in seen and digest not in source_records:
            values = " ".join(format_time_ms(value) for value in overrides[digest])
            lines.append(f"{digest}={values}")
    output.write_text("\n".join(lines) + "\n", encoding="utf-8")


def build_empty_database(
    songlengths: Path,
    output: Path,
    tail_bytes: int,
    dir_entries: int,
    block_shift: int,
) -> None:
    command = [
        sys.executable,
        str(BUILD_LIDX),
        str(songlengths),
        str(output),
        "--tail-size",
        str(tail_bytes),
        "--dir-entries",
        str(dir_entries),
        "--block-shift",
        str(block_shift),
    ]
    subprocess.run(command, check=True)


def inject_streams(database: Path, output: Path, streams: list[StreamInfo]) -> dict[str, int]:
    blob = bytearray(database.read_bytes())
    if len(blob) < LIDX_HEADER.size or blob[:4] != b"LIDX":
        raise ValueError("generated database is missing LIDX")
    fields = LIDX_HEADER.unpack_from(blob, 0)
    lengths_offset, lengths_size = fields[9], fields[10]
    usdc_base = align_up(lengths_offset + lengths_size, 512)
    if blob[usdc_base : usdc_base + 4] != b"USDC":
        raise ValueError(f"generated database is missing USDC at {usdc_base}")

    header = bytearray(blob[usdc_base : usdc_base + USDC_HEADER_SIZE])
    block_shift = header[5]
    entry_size = struct.unpack_from("<H", header, 6)[0]
    if entry_size != USDC_ENTRY_SIZE:
        raise ValueError(f"unsupported USDC entry size {entry_size}")
    dir_count, dir_offset, bitmap_offset, data_offset, total_blocks = struct.unpack_from(
        "<IIIII", header, 16
    )
    block_size = 1 << block_shift
    bitmap_size = (total_blocks + 7) // 8
    bitmap = bytearray(blob[usdc_base + bitmap_offset : usdc_base + bitmap_offset + bitmap_size])

    if len(streams) > dir_count:
        raise ValueError(f"{len(streams)} streams exceed {dir_count} directory entries")

    next_block = 0
    used_blocks = 0
    for index, stream in enumerate(streams):
        data = stream.stream_path.read_bytes()
        blocks = math.ceil(len(data) / block_size)
        while next_block < total_blocks and (bitmap[next_block >> 3] >> (next_block & 7)) & 1:
            next_block += 1
        first_block = next_block
        if first_block + blocks > total_blocks:
            raise ValueError(
                f"USDC tail is full while adding {stream.filename} subtune {stream.subtune + 1}"
            )
        for block in range(first_block, first_block + blocks):
            if (bitmap[block >> 3] >> (block & 7)) & 1:
                raise ValueError("allocator encountered a fragmented block run")
        data_abs = usdc_base + data_offset + first_block * block_size
        alloc_size = blocks * block_size
        blob[data_abs : data_abs + len(data)] = data
        blob[data_abs + len(data) : data_abs + alloc_size] = b"\0" * (alloc_size - len(data))
        for block in range(first_block, first_block + blocks):
            bitmap[block >> 3] |= 1 << (block & 7)

        entry = bytearray(USDC_ENTRY_SIZE)
        entry[0] = 1  # LIVE
        entry[1] = 1  # UZSD
        struct.pack_into("<H", entry, 2, stream.flags)
        entry[4:20] = bytes.fromhex(stream.digest_hex)
        struct.pack_into(
            "<IIHHHHII",
            entry,
            20,
            stream.stream_size,
            stream.actual_ms,
            stream.subtune,
            stream.songs,
            stream.tick_hz,
            0,
            first_block,
            blocks,
        )
        put_cstr(entry, 44, 32, stream.title)
        put_cstr(entry, 76, 32, stream.author)
        put_cstr(entry, 108, 16, stream.released)
        struct.pack_into("<I", entry, 124, crc_zeroed(entry, 124))
        entry_abs = usdc_base + dir_offset + index * entry_size
        blob[entry_abs : entry_abs + entry_size] = entry

        next_block = first_block + blocks
        used_blocks += blocks

    blob[usdc_base + bitmap_offset : usdc_base + bitmap_offset + bitmap_size] = bitmap
    struct.pack_into("<III", header, 36, used_blocks, next_block, len(streams))
    struct.pack_into("<I", header, 48, 0)
    struct.pack_into("<I", header, 48, zlib.crc32(header) & 0xFFFFFFFF)
    blob[usdc_base : usdc_base + USDC_HEADER_SIZE] = header

    temporary = output.with_suffix(output.suffix + ".tmp")
    temporary.write_bytes(blob)
    temporary.replace(output)
    return {
        "usdc_base": usdc_base,
        "block_size": block_size,
        "total_blocks": total_blocks,
        "used_blocks": used_blocks,
        "free_blocks": total_blocks - used_blocks,
        "live_entries": len(streams),
        "database_bytes": len(blob),
    }


def c_escape(text: str) -> str:
    result = []
    for char in text:
        code = ord(char)
        if char in ('\\', '"'):
            result.append("\\" + char)
        elif 32 <= code <= 126:
            result.append(char)
        else:
            result.append("_")
    return "".join(result)


def write_prebuilt_header(path: Path, sap_infos: list[SapInfo]) -> None:
    lines = [
        "/* Generated by db-tool/build_custom_database.py. */",
        "#ifndef UZEPOKEY_PREBUILT_SAPS_INC",
        "#define UZEPOKEY_PREBUILT_SAPS_INC",
        f"#define UZEPOKEY_PREBUILT_COUNT {len(sap_infos)}u",
    ]
    if sap_infos:
        lines.append(
            "static const UzePokeyPrebuiltInfo g_prebuilt_saps[UZEPOKEY_PREBUILT_COUNT] PROGMEM = {"
        )
        for info in sap_infos:
            digest = ",".join(f"0x{value:02x}" for value in bytes.fromhex(info.digest_hex))
            lines.append(
                f'    {{ "{c_escape(info.filename)}", {{ {digest} }}, {info.songs}u }},'
            )
        lines.append("};")
    lines.extend(["#endif", ""])
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines), encoding="utf-8")


def validate_database(output: Path, streams: list[StreamInfo]) -> None:
    blob = output.read_bytes()
    fields = LIDX_HEADER.unpack_from(blob, 0)
    usdc_base = align_up(fields[9] + fields[10], 512)
    header = bytearray(blob[usdc_base : usdc_base + USDC_HEADER_SIZE])
    expected_header_crc = struct.unpack_from("<I", header, 48)[0]
    if crc_zeroed(header, 48) != expected_header_crc:
        raise ValueError("USDC header CRC mismatch")
    block_shift = header[5]
    entry_size = struct.unpack_from("<H", header, 6)[0]
    dir_count, dir_offset, data_offset = (
        struct.unpack_from("<I", header, 16)[0],
        struct.unpack_from("<I", header, 20)[0],
        struct.unpack_from("<I", header, 28)[0],
    )
    block_size = 1 << block_shift
    found: dict[tuple[str, int], bytes] = {}
    for index in range(dir_count):
        offset = usdc_base + dir_offset + index * entry_size
        entry = bytearray(blob[offset : offset + entry_size])
        if len(entry) != entry_size or entry[0] != 1 or entry[1] != 1:
            continue
        expected_crc = struct.unpack_from("<I", entry, 124)[0]
        if crc_zeroed(entry, 124) != expected_crc:
            raise ValueError(f"USDC entry {index} CRC mismatch")
        digest = bytes(entry[4:20]).hex()
        size = struct.unpack_from("<I", entry, 20)[0]
        subtune = struct.unpack_from("<H", entry, 28)[0]
        first_block = struct.unpack_from("<I", entry, 36)[0]
        stream_offset = usdc_base + data_offset + first_block * block_size
        stream = bytes(blob[stream_offset : stream_offset + size])
        if len(stream) != size or stream[:4] != b"UZPD":
            raise ValueError(f"USDC entry {index} stream is invalid")
        found[(digest, subtune)] = stream
    for expected in streams:
        key = (expected.digest_hex, expected.subtune)
        actual = found.get(key)
        if actual is None:
            raise ValueError(f"missing cached entry {expected.filename} subtune {expected.subtune + 1}")
        if actual != expected.stream_path.read_bytes():
            raise ValueError(f"cached data mismatch for {expected.filename} subtune {expected.subtune + 1}")


def manifest_stream(stream: StreamInfo, retain_stream_path: bool) -> dict[str, object]:
    result = asdict(stream)
    result["sap_path"] = str(result["sap_path"])
    result["stream_path"] = str(result["stream_path"]) if retain_stream_path else None
    return result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Pre-emulate ASMA SAP type B/C subtunes and build a UzePOKEY database"
    )
    parser.add_argument(
        "inputs", nargs="*", type=Path,
        help=".sap files or directories; default db-tool/saps",
    )
    parser.add_argument(
        "-o", "--output", type=Path,
        default=SCRIPT_DIR / "ASMA_writable.bin",
        help="output appended database binary; default db-tool/ASMA_writable.bin",
    )
    parser.add_argument(
        "--override-songlengths", type=Path, default=DEFAULT_OVERRIDE_SONGLENGTHS,
        help="optional MD5-specific corrections checked before SAP TIME tags",
    )
    parser.add_argument(
        "--default-length",
        default="3:00",
        help="duration used for missing subtune lengths; use 'none' to fail",
    )
    parser.add_argument(
        "--tail-size",
        default="auto",
        help="USDC tail size such as 512M; default auto sizes to the selected ASMA subset",
    )
    parser.add_argument(
        "--reserve",
        default="1M",
        help="extra free USDC data space when --tail-size=auto; ignored for fixed sizes",
    )
    parser.add_argument("--dir-entries", type=int, default=DEFAULT_DIR_ENTRIES)
    parser.add_argument("--block-shift", type=int, default=DEFAULT_BLOCK_SHIFT)
    parser.add_argument("-j", "--jobs", type=int, default=max(1, min(8, os.cpu_count() or 1)))
    parser.add_argument("--no-recursive", action="store_true", help="do not recurse into input directories")
    parser.add_argument(
        "--spi-banks", type=int, default=DEFAULT_SPI_BANKS,
        help="target cached-playback SPI RAM bank count (64 KiB per bank); default 64 (4 MiB)",
    )
    parser.add_argument(
        "--allow-truncated", action="store_true",
        help="accept streams whose raw capture stopped before the requested duration",
    )
    parser.add_argument(
        "--skip-oversize", action="store_true",
        help="omit cached streams larger than the selected SPI RAM instead of failing",
    )
    parser.add_argument("--keep-streams", type=Path, help="retain generated .UZPD files in this directory")
    parser.add_argument("--manifest", type=Path, help="manifest JSON path; defaults beside output")
    parser.add_argument("--prebuilt-header", type=Path, help="generate AVR filename/MD5 lookup include")
    parser.add_argument("--copy-saps", dest="copy_saps", type=Path, help="copy source SAP files into this directory")
    parser.add_argument("--rebuild-converter", action="store_true")
    args = parser.parse_args(argv)

    started = time.monotonic()
    if args.spi_banks < 2 or args.spi_banks > 64:
        raise ValueError("--spi-banks must be between 2 and 64")
    stream_capacity = args.spi_banks * SPI_BANK_SIZE
    input_paths = args.inputs or [SCRIPT_DIR / "saps"]
    sap_paths = discover_saps(input_paths, recursive=not args.no_recursive)
    if not sap_paths:
        raise ValueError("no .sap files found")
    override_lengths: dict[str, list[int]] = {}
    if args.override_songlengths.is_file():
        override_lengths, _ = parse_songlengths(args.override_songlengths)
    default_ms = None if args.default_length.lower() == "none" else parse_time_ms(args.default_length)

    sap_infos: list[SapInfo] = []
    seen_digest: dict[str, Path] = {}
    for path in sap_paths:
        info = inspect_sap(path, override_lengths, default_ms)
        if info is None:
            continue
        previous = seen_digest.get(info.digest_hex)
        if previous is not None:
            print(f"Skipping duplicate SAP content: {path} (same as {previous})")
            continue
        seen_digest[info.digest_hex] = path
        sap_infos.append(info)

    stream_count = sum(info.songs for info in sap_infos)
    if stream_count > args.dir_entries:
        raise ValueError(
            f"{stream_count} subtunes exceed --dir-entries={args.dir_entries}; increase it"
        )
    print(f"Found {len(sap_infos)} supported unique SAP files with {stream_count} subtunes")
    for info in sap_infos:
        print(
            f"  {info.filename}: {info.songs} subtune(s), {info.digest_hex}, lengths={info.length_source}"
        )

    ensure_converter(args.rebuild_converter)

    args.output = args.output.resolve()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    manifest_path = (args.manifest or args.output.with_suffix(args.output.suffix + ".manifest.json")).resolve()

    temporary_context = None
    if args.keep_streams:
        stream_dir = args.keep_streams.resolve()
        stream_dir.mkdir(parents=True, exist_ok=True)
    else:
        temporary_context = tempfile.TemporaryDirectory(prefix="uzepokey-build-")
        stream_dir = Path(temporary_context.name)

    tasks: list[tuple[SapInfo, int, int, Path, int]] = []
    for info in sap_infos:
        for subtune, length_ms in enumerate(info.lengths_ms):
            tasks.append((info, subtune, length_ms, stream_dir / safe_stream_name(info, subtune), args.spi_banks))

    streams: list[StreamInfo] = []
    jobs = max(1, min(args.jobs, len(tasks)))
    print(f"Capturing {len(tasks)} stream(s) with {jobs} native worker(s)...")
    if jobs == 1:
        for number, task in enumerate(tasks, 1):
            result = capture_one(task)
            streams.append(result)
            print(
                f"  [{number}/{len(tasks)}] {result.filename} {result.subtune + 1}/{result.songs}: "
                f"{result.stream_size:,} bytes (raw {result.raw_stream_size:,})"
            )
    else:
        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as executor:
            future_map = {executor.submit(capture_one, task): task for task in tasks}
            completed = 0
            for future in concurrent.futures.as_completed(future_map):
                result = future.result()
                streams.append(result)
                completed += 1
                print(
                    f"  [{completed}/{len(tasks)}] {result.filename} {result.subtune + 1}/{result.songs}: "
                    f"{result.stream_size:,} bytes (raw {result.raw_stream_size:,})"
                )
    streams.sort(key=lambda item: (item.filename.lower(), item.subtune))

    oversized = [stream for stream in streams if stream.stream_size > stream_capacity]
    skipped_oversize: list[StreamInfo] = []
    if oversized:
        details = ", ".join(
            f"{item.filename}#{item.subtune + 1} ({item.stream_size:,} bytes)"
            for item in oversized[:8]
        )
        if not args.skip_oversize:
            raise ValueError(
                f"{len(oversized)} stream(s) exceed {args.spi_banks} target SPI RAM "
                f"banks ({stream_capacity:,} cached-playback bytes available): {details}; "
                "use --skip-oversize to build the compatible subset"
            )
        skipped_oversize = oversized
        streams = [stream for stream in streams if stream.stream_size <= stream_capacity]
        print(f"Skipping {len(skipped_oversize)} oversized stream(s): {details}")

    truncated = [stream for stream in streams if stream.flags & UZSD_FLAG_TRUNCATED]
    if truncated and not args.allow_truncated:
        details = []
        for item in truncated[:8]:
            details.append(
                f"{item.filename}#{item.subtune + 1} "
                f"({format_time_ms(item.requested_ms)}, lengths={item.length_source})"
            )
        names = ", ".join(details)
        reasons = set()
        for item in truncated:
            if item.flags & UZSD_FLAG_EVENT_OVERFLOW:
                reasons.add("ordered-write limit")
            if item.flags & UZSD_FLAG_CAPACITY:
                reasons.add("SPI capacity")
        reason_text = ", ".join(sorted(reasons)) or "capture stopped early"
        raise ValueError(
            f"{len(truncated)} stream(s) were truncated ({reason_text}); target has "
            f"{args.spi_banks} SPI RAM banks ({stream_capacity:,} raw capture bytes): {names}"
        )

    used_data_bytes = sum(align_up(stream.stream_size, 1 << args.block_shift) for stream in streams)
    tail_arg = parse_size(args.tail_size)
    reserve_bytes = parse_size(args.reserve)
    if reserve_bytes < 0:
        raise ValueError("--reserve cannot be auto")
    if tail_arg < 0:
        tail_bytes = automatic_tail_size(
            used_data_bytes, reserve_bytes, args.dir_entries, args.block_shift
        )
    else:
        tail_bytes = tail_arg
    if tail_bytes <= 0:
        raise ValueError("--tail-size must leave a writable USDC region")
    if tail_bytes > 0xFFFFFFFF:
        raise ValueError("--tail-size exceeds the 32-bit UzePOKEY/Petit FatFs format limit")
    data_offset, total_blocks, data_capacity = usdc_layout(
        tail_bytes, args.dir_entries, args.block_shift
    )
    if used_data_bytes > data_capacity:
        raise ValueError(
            f"USDC tail is too small: streams need {used_data_bytes:,} bytes but "
            f"only {data_capacity:,} bytes are allocatable"
        )
    free_after_build = data_capacity - used_data_bytes
    print(
        f"Stream allocation: {used_data_bytes:,} bytes; USDC tail: {tail_bytes:,} bytes; "
        f"writable free space after build: {free_after_build:,} bytes"
    )

    with tempfile.TemporaryDirectory(prefix="uzepokey-db-") as db_temp_name:
        db_temp = Path(db_temp_name)
        merged_lengths = db_temp / "Songlengths.generated.md5"
        empty_database = db_temp / "database.empty.bin"
        merged_lengths.write_text(
            "\n".join(
                f"{info.digest_hex}=" + " ".join(format_time_ms(v) for v in info.lengths_ms)
                for info in sap_infos
            ) + "\n", encoding="utf-8"
        )
        build_empty_database(
            merged_lengths,
            empty_database,
            tail_bytes,
            args.dir_entries,
            args.block_shift,
        )
        database_info = inject_streams(empty_database, args.output, streams)

    validate_database(args.output, streams)

    header_path = args.prebuilt_header.resolve() if args.prebuilt_header else None
    prebuilt_infos = sap_infos
    if header_path and len(sap_infos) > 63:
        print(
            f"Prebuilt filename lookup disabled: {len(sap_infos)} SAP files exceed the "
            "63-entry AVR table; the full set remains available through the USDC browser"
        )
        prebuilt_infos = []
    elif header_path and any(
        len(info.filename.encode("ascii", errors="replace")) >= 32 for info in sap_infos
    ):
        print(
            "Prebuilt filename lookup disabled: one or more SAP filenames exceed 31 bytes; "
            "the full set remains available through the USDC browser"
        )
        prebuilt_infos = []
    if header_path:
        write_prebuilt_header(header_path, prebuilt_infos)

    if args.copy_saps:
        copy_dir = args.copy_saps.resolve()
        copy_dir.mkdir(parents=True, exist_ok=True)
        for info in sap_infos:
            shutil.copy2(info.path, copy_dir / info.filename)

    manifest = {
        "format": "UzePOKEY ASMA database manifest v1",
        "created_unix": int(time.time()),
        "output": str(args.output),
        "songlengths": "SAP TIME headers",
        "override_songlengths": str(args.override_songlengths.resolve()) if args.override_songlengths.is_file() else None,
        "sap_files": [
            {
                **asdict(info),
                "path": str(info.path),
                "lengths_ms": list(info.lengths_ms),
            }
            for info in sap_infos
        ],
        "streams": [manifest_stream(stream, args.keep_streams is not None) for stream in streams],
        "database": database_info,
        "tail_bytes": tail_bytes,
        "usdc_data_offset": data_offset,
        "usdc_total_blocks": total_blocks,
        "writable_free_bytes": free_after_build,
        "truncated_streams": len(truncated),
        "oversize_streams_skipped": len(skipped_oversize),
        "spi_banks": args.spi_banks,
        "spi_stream_capacity": stream_capacity,
        "prebuilt_header": str(header_path) if header_path else None,
        "prebuilt_lookup_entries": len(prebuilt_infos) if header_path else 0,
    }
    manifest_path.parent.mkdir(parents=True, exist_ok=True)
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    elapsed = time.monotonic() - started
    print(f"Validated {len(streams)} cached stream(s)")
    print(f"Database: {args.output} ({args.output.stat().st_size:,} bytes)")
    print(f"Manifest: {manifest_path}")
    if header_path:
        print(f"Prebuilt lookup: {header_path}")
    print(f"Completed in {elapsed:.2f} seconds")

    if temporary_context is not None:
        temporary_context.cleanup()
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"build failed: {error}", file=sys.stderr)
        raise SystemExit(1)
