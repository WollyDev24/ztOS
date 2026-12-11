#!/usr/bin/env python3
"""ztrecovery-pack.py: Repack any TWRP recovery.img with ztRecovery + Metro fonts.

Preserves the exact kernel, DTBH/DT, second stage, boot header flags, and
SEANDROIDENFORCE trailer from the base TWRP image while swapping the recovery
frontend binary (keeping the original TWRP binary as twrp-recovery fallback).
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import lzma
import os
import stat
import struct
import subprocess
import sys
import tarfile
from dataclasses import dataclass
from pathlib import Path
from typing import List, Optional, Tuple


@dataclass
class CpioEntry:
    ino: int
    mode: int
    uid: int
    gid: int
    nlink: int
    mtime: int
    devmajor: int
    devminor: int
    rdevmajor: int
    rdevminor: int
    name: str
    data: bytes


def align_up(n: int, boundary: int) -> int:
    return ((n + boundary - 1) // boundary) * boundary


def pad_bytes(data: bytes, boundary: int) -> bytes:
    rem = (-len(data)) % boundary
    return data + (b"\x00" * rem)


def parse_cpio_newc(raw: bytes) -> List[CpioEntry]:
    entries: List[CpioEntry] = []
    pos = 0
    while pos + 110 <= len(raw):
        if raw[pos:pos + 6] != b"070701":
            raise ValueError(f"Invalid CPIO magic at offset {pos}: {raw[pos:pos + 6]!r}")
        ino = int(raw[pos + 6:pos + 14], 16)
        mode = int(raw[pos + 14:pos + 22], 16)
        uid = int(raw[pos + 22:pos + 30], 16)
        gid = int(raw[pos + 30:pos + 38], 16)
        nlink = int(raw[pos + 38:pos + 46], 16)
        mtime = int(raw[pos + 46:pos + 54], 16)
        filesize = int(raw[pos + 54:pos + 62], 16)
        devmajor = int(raw[pos + 62:pos + 70], 16)
        devminor = int(raw[pos + 70:pos + 78], 16)
        rdevmajor = int(raw[pos + 78:pos + 86], 16)
        rdevminor = int(raw[pos + 86:pos + 94], 16)
        namesize = int(raw[pos + 94:pos + 102], 16)
        name_start = pos + 110
        name = raw[name_start:name_start + namesize - 1].decode("utf-8", "surrogateescape")
        data_start = align_up(name_start + namesize, 4)
        data = raw[data_start:data_start + filesize]
        if name == "TRAILER!!!":
            break
        entries.append(CpioEntry(
            ino=ino, mode=mode, uid=uid, gid=gid, nlink=nlink, mtime=mtime,
            devmajor=devmajor, devminor=devminor, rdevmajor=rdevmajor, rdevminor=rdevminor,
            name=name, data=data,
        ))
        pos = align_up(data_start + filesize, 4)
    return entries


def build_cpio_newc(entries: List[CpioEntry]) -> bytes:
    out = bytearray()
    for idx, e in enumerate(entries, start=1):
        name_b = e.name.encode("utf-8", "surrogateescape") + b"\x00"
        ino = e.ino if e.ino else idx
        hdr = (
            f"070701"
            f"{ino:08x}{e.mode:08x}{e.uid:08x}{e.gid:08x}{e.nlink:08x}"
            f"{e.mtime:08x}{len(e.data):08x}"
            f"{e.devmajor:08x}{e.devminor:08x}{e.rdevmajor:08x}{e.rdevminor:08x}"
            f"{len(name_b):08x}00000000"
        ).encode("ascii")
        out.extend(hdr)
        out.extend(name_b)
        while len(out) % 4 != 0:
            out.append(0)
        out.extend(e.data)
        while len(out) % 4 != 0:
            out.append(0)

    trailer_name = b"TRAILER!!!\x00"
    thdr = (
        f"070701"
        f"{0:08x}{0:08x}{0:08x}{0:08x}{1:08x}{0:08x}{0:08x}"
        f"{0:08x}{0:08x}{0:08x}{0:08x}{len(trailer_name):08x}00000000"
    ).encode("ascii")
    out.extend(thdr)
    out.extend(trailer_name)
    while len(out) % 512 != 0:
        out.append(0)
    return bytes(out)


def detect_and_decompress_ramdisk(rdata: bytes) -> Tuple[str, bytes]:
    if rdata.startswith(b"\xfd7zXZ\x00"):
        return "xz", lzma.decompress(rdata)
    if rdata.startswith(b"\x1f\x8b"):
        return "gzip", gzip.decompress(rdata)
    if rdata.startswith(b"\x02\x21\x4c\x18"):
        raw = subprocess.check_output(["lz4", "-dc"], input=rdata)
        return "lz4", raw
    if rdata.startswith(b"070701"):
        return "raw", rdata
    raise ValueError(f"Unsupported ramdisk compression magic: {rdata[:8].hex()}")


def compress_ramdisk(comp: str, raw: bytes) -> bytes:
    if comp == "xz":
        # CRITICAL: Linux kernel unxz only supports CHECK_CRC32 (not Python's default CHECK_CRC64).
        # Use 32 MiB LZMA2 dictionary (preset=8) matching stock Exynos TWRP for compact ramdisk size.
        return lzma.compress(
            raw,
            format=lzma.FORMAT_XZ,
            check=lzma.CHECK_CRC32,
            filters=[{"id": lzma.FILTER_LZMA2, "preset": 8, "dict_size": 32 * 1024 * 1024}],
        )
    if comp == "gzip":
        return gzip.compress(raw, compresslevel=9)
    if comp == "lz4":
        return subprocess.check_output(["lz4", "-l", "-9", "-c"], input=raw)
    return raw


@dataclass
class BootImg:
    header: bytearray
    page_size: int
    kernel: bytes
    ramdisk: bytes
    second: bytes
    dt: bytes
    has_seandroid: bool
    os_ver: int


def parse_bootimg(path: Path) -> BootImg:
    raw = path.read_bytes()
    if raw[:8] != b"ANDROID!":
        raise ValueError(f"{path} does not start with ANDROID! magic")
    ksize, kaddr, rsize, raddr, ssize, saddr, tags, psize, dt_size, os_ver = struct.unpack("<10I", raw[8:48])
    hdr = bytearray(raw[:psize])

    off = psize
    kernel = raw[off:off + ksize]
    off += align_up(ksize, psize)

    ramdisk = raw[off:off + rsize]
    off += align_up(rsize, psize)

    second = raw[off:off + ssize]
    off += align_up(ssize, psize)

    dt = raw[off:off + dt_size]
    has_seandroid = b"SEANDROIDENFORCE" in raw[off:]

    return BootImg(
        header=hdr, page_size=psize, kernel=kernel, ramdisk=ramdisk,
        second=second, dt=dt, has_seandroid=has_seandroid, os_ver=os_ver,
    )


def ensure_dir_entry(entries: List[CpioEntry], dir_path: str, next_ino: int) -> int:
    for e in entries:
        if e.name == dir_path:
            return next_ino
    entries.append(CpioEntry(
        ino=next_ino,
        mode=stat.S_IFDIR | 0o755,
        uid=0, gid=0, nlink=2, mtime=0,
        devmajor=0, devminor=0, rdevmajor=0, rdevminor=0,
        name=dir_path, data=b"",
    ))
    return next_ino + 1


def upsert_file_entry(entries: List[CpioEntry], path: str, data: bytes, mode: int, next_ino: int) -> int:
    for e in entries:
        if e.name == path:
            e.mode = mode
            e.data = data
            return next_ino
    entries.append(CpioEntry(
        ino=next_ino,
        mode=mode,
        uid=0, gid=0, nlink=1, mtime=0,
        devmajor=0, devminor=0, rdevmajor=0, rdevminor=0,
        name=path, data=data,
    ))
    return next_ino + 1


def find_default_fonts(repo_root: Path, need_mono: bool) -> List[Tuple[str, Path]]:
    zrnui_dir = repo_root / "third_party" / "zrn-sdk" / "zrnui" / "fonts" / "selawik"
    legacy_dir = repo_root / "os" / "fonts" / "selawik"
    fonts: List[Tuple[str, Path]] = []
    for name in ("selawkl.ttf", "selawksl.ttf", "selawk.ttf", "selawksb.ttf", "selawkb.ttf"):
        p = zrnui_dir / name if (zrnui_dir / name).is_file() else legacy_dir / name
        if not p.is_file():
            raise FileNotFoundError(f"Missing Selawik font: {p}")
        fonts.append((name, p))
    if need_mono:
        for mono in (
            Path("/usr/share/fonts/TTF/DejaVuSansMono.ttf"),
            Path("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"),
        ):
            if mono.is_file():
                fonts.append(("DejaVuSansMono.ttf", mono))
                break
    return fonts


def find_theme_ini(repo_root: Path) -> Path:
    theme_path = repo_root / "third_party" / "zrn-sdk" / "zrnui" / "theme" / "theme.ini"
    if not theme_path.is_file():
        raise FileNotFoundError(f"Missing zrnui theme.ini: {theme_path}")
    return theme_path


TRIM_TWRES_FONTS = {
    "twres/fonts/DroidSansFallback.ttf",
    "twres/fonts/NotoSansCJKjp-Regular.ttf",
    "twres/fonts/Sinhala.ttf",
}


def verify_packed_image(out_path: Path, orig: BootImg, expect_fallback: bool, max_ramdisk: int) -> None:
    packed = parse_bootimg(out_path)
    if packed.kernel != orig.kernel:
        raise AssertionError("Packed kernel differs from base TWRP kernel!")
    if packed.dt != orig.dt:
        raise AssertionError("Packed DTBH/DT differs from base TWRP DTBH!")
    if orig.has_seandroid and not packed.has_seandroid:
        raise AssertionError("Missing SEANDROIDENFORCE trailer!")
    if max_ramdisk > 0 and len(packed.ramdisk) > max_ramdisk:
        raise AssertionError(
            f"Packed ramdisk ({len(packed.ramdisk)} B) exceeds max_ramdisk ({max_ramdisk} B)"
        )

    comp, cpio_raw = detect_and_decompress_ramdisk(packed.ramdisk)
    if comp == "xz":
        dec = lzma.LZMADecompressor()
        dec.decompress(packed.ramdisk)
        if dec.check != lzma.CHECK_CRC32:
            raise AssertionError(f"XZ check type is {dec.check}, expected CHECK_CRC32 ({lzma.CHECK_CRC32})")

    entries = {e.name: e for e in parse_cpio_newc(cpio_raw)}
    rec_path = "system/bin/recovery" if "system/bin/recovery" in entries else "sbin/recovery"
    if rec_path not in entries:
        raise AssertionError("Missing recovery binary in packed ramdisk")
    rec_data = entries[rec_path].data
    if rec_data[:4] != b"\x7fELF" or struct.unpack("<H", rec_data[18:20])[0] != 183:
        raise AssertionError(f"{rec_path} is not an AArch64 ELF binary")
    e_phoff = struct.unpack("<Q", rec_data[32:40])[0]
    e_phentsize, e_phnum = struct.unpack("<HH", rec_data[54:58])
    for idx in range(e_phnum):
        off = e_phoff + idx * e_phentsize
        if off + 4 <= len(rec_data):
            p_type = struct.unpack("<I", rec_data[off:off + 4])[0]
            if p_type == 3:
                raise AssertionError(f"{rec_path} is dynamically linked (PT_INTERP present); static linking is required")

    if expect_fallback:
        fb_path = rec_path.replace("recovery", "twrp-recovery")
        if fb_path not in entries or entries[fb_path].data[:4] != b"\x7fELF":
            raise AssertionError(f"Missing Classic TWRP fallback binary at {fb_path}")

    for req_font in (
        "res/ztrecovery/fonts/selawkl.ttf",
        "res/ztrecovery/fonts/selawksl.ttf",
        "res/ztrecovery/fonts/selawk.ttf",
        "res/ztrecovery/fonts/selawksb.ttf",
        "res/ztrecovery/fonts/selawkb.ttf",
    ):
        if req_font not in entries:
            raise AssertionError(f"Missing bundled font {req_font}")
    if "res/ztrecovery/theme.ini" not in entries:
        raise AssertionError("Missing bundled res/ztrecovery/theme.ini")

    mono_ok = ("twres/fonts/DroidSansMono.ttf" in entries) or ("res/ztrecovery/fonts/DejaVuSansMono.ttf" in entries)
    if not mono_ok:
        raise AssertionError("Missing monospace font (DroidSansMono.ttf or DejaVuSansMono.ttf)")

    print(f"VERIFIED {out_path}: {out_path.stat().st_size} bytes, ramdisk={len(packed.ramdisk)} B ({comp}, CRC32), "
          f"kernel+dtbh exact match, {rec_path}=static arm64 ELF, 5 Selawik fonts + theme.ini OK")


def main() -> int:
    ap = argparse.ArgumentParser(description="Repack a TWRP recovery.img with ztRecovery.")
    ap.add_argument("--twrp", required=True, type=Path, help="Input base TWRP recovery.img (read-only)")
    ap.add_argument("--binary", required=True, type=Path, help="Compiled static arm64 ztrecovery binary")
    ap.add_argument("-o", "--output", required=True, type=Path, help="Output packed recovery.img")
    ap.add_argument("--max-size", type=int, default=0, help="Max output image size in bytes (default: input size or 46 MiB)")
    ap.add_argument("--max-ramdisk", type=int, default=0, help="Max compressed ramdisk size in bytes (default: 16 MiB - 64 KiB when DTBH present)")
    ap.add_argument("--no-trim-twres-fonts", action="store_true", help="Keep large CJK/Sinhala/Fallback fonts in twres/fonts")
    ap.add_argument("--no-twrp-fallback", action="store_true", help="Do not keep original TWRP as twrp-recovery")
    ap.add_argument("--device", default="", help="Optional device codename for res/ztrecovery/device.conf")
    ap.add_argument("--model", default="", help="Optional device model for res/ztrecovery/device.conf")
    ap.add_argument("--odin-tar", type=Path, default=None, help="Optional Odin/Heimdall .tar containing recovery.img")
    ap.add_argument("--verify", action="store_true", help="Verify packed image after writing")
    args = ap.parse_args()

    repo_root = Path(__file__).resolve().parents[2]
    zt_bin = args.binary.read_bytes()
    if zt_bin[:4] != b"\x7fELF" or struct.unpack("<H", zt_bin[18:20])[0] != 183:
        print(f"ERROR: {args.binary} is not an AArch64 ELF binary", file=sys.stderr)
        return 1

    base = parse_bootimg(args.twrp)
    orig_size = args.twrp.stat().st_size
    max_size = args.max_size if args.max_size > 0 else max(orig_size, 48234496)
    # Samsung Exynos S-Boot loads ramdisk at 0x89000000 and DTBH at 0x8a000000 (16 MiB window).
    max_ramdisk = args.max_ramdisk if args.max_ramdisk > 0 else ((16 * 1024 * 1024 - 65536) if len(base.dt) > 0 else 0)

    comp, cpio_raw = detect_and_decompress_ramdisk(base.ramdisk)
    entries = parse_cpio_newc(cpio_raw)

    rec_entry: Optional[CpioEntry] = None
    has_twres_mono = False
    for e in entries:
        if e.name in ("system/bin/recovery", "sbin/recovery"):
            rec_entry = e
        if e.name == "twres/fonts/DroidSansMono.ttf":
            has_twres_mono = True
    if rec_entry is None:
        print("ERROR: Could not find system/bin/recovery or sbin/recovery in base TWRP ramdisk", file=sys.stderr)
        return 1

    rec_path = rec_entry.name
    fb_path = rec_path.replace("recovery", "twrp-recovery")
    max_ino = max((e.ino for e in entries), default=100) + 1

    if not args.no_twrp_fallback:
        # Keep original TWRP binary at twrp-recovery
        orig_twrp_data = rec_entry.data
        max_ino = upsert_file_entry(entries, fb_path, orig_twrp_data, stat.S_IFREG | 0o755, max_ino)

    # Replace recovery binary with ztrecovery
    rec_entry.data = zt_bin
    rec_entry.mode = stat.S_IFREG | 0o755

    # Inject Selawik fonts (plus DejaVuSansMono only if twres/fonts/DroidSansMono.ttf is absent)
    for d in ("res", "res/ztrecovery", "res/ztrecovery/fonts"):
        max_ino = ensure_dir_entry(entries, d, max_ino)

    for fname, fpath in find_default_fonts(repo_root, need_mono=not has_twres_mono):
        max_ino = upsert_file_entry(
            entries, f"res/ztrecovery/fonts/{fname}", fpath.read_bytes(), stat.S_IFREG | 0o644, max_ino
        )

    theme_path = find_theme_ini(repo_root)
    max_ino = upsert_file_entry(
        entries, "res/ztrecovery/theme.ini", theme_path.read_bytes(), stat.S_IFREG | 0o644, max_ino
    )

    if args.device or args.model:
        conf = f"device={args.device}\nmodel={args.model}\n".encode("utf-8")
        max_ino = upsert_file_entry(entries, "res/ztrecovery/device.conf", conf, stat.S_IFREG | 0o644, max_ino)

    # Trim huge non-Latin TWRP fallback fonts when Samsung DTBH 16 MiB ramdisk limit applies
    if max_ramdisk > 0 and not args.no_trim_twres_fonts:
        entries = [e for e in entries if e.name not in TRIM_TWRES_FONTS]

    new_cpio = build_cpio_newc(entries)
    new_ramdisk = compress_ramdisk(comp, new_cpio)

    if max_ramdisk > 0 and len(new_ramdisk) > max_ramdisk:
        print(
            f"ERROR: Packed ramdisk ({len(new_ramdisk)} bytes) exceeds S-Boot limit ({max_ramdisk} bytes)",
            file=sys.stderr,
        )
        return 1

    # Patch boot header: ramdisk_size (offset 16) and SHA-1 id (offset 576..608)
    hdr = bytearray(base.header)
    struct.pack_into("<I", hdr, 16, len(new_ramdisk))

    sha = hashlib.sha1()
    sha.update(base.kernel)
    sha.update(struct.pack("<I", len(base.kernel)))
    sha.update(new_ramdisk)
    sha.update(struct.pack("<I", len(new_ramdisk)))
    sha.update(base.second)
    sha.update(struct.pack("<I", len(base.second)))
    if len(base.dt) > 0:
        sha.update(base.dt)
        sha.update(struct.pack("<I", len(base.dt)))
    hdr[576:608] = sha.digest().ljust(32, b"\x00")

    out_bytes = bytearray()
    out_bytes.extend(hdr)
    out_bytes.extend(pad_bytes(base.kernel, base.page_size))
    out_bytes.extend(pad_bytes(new_ramdisk, base.page_size))
    out_bytes.extend(pad_bytes(base.second, base.page_size))
    out_bytes.extend(pad_bytes(base.dt, base.page_size))
    if base.has_seandroid:
        out_bytes.extend(b"SEANDROIDENFORCE")

    if len(out_bytes) > max_size:
        print(f"ERROR: Packed image ({len(out_bytes)} bytes) exceeds max size ({max_size} bytes)", file=sys.stderr)
        return 1

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(out_bytes)
    print(f"Packed {args.output}: {len(out_bytes)} bytes ({len(out_bytes) / (1024 * 1024):.2f} MiB), "
          f"ramdisk {len(base.ramdisk)} -> {len(new_ramdisk)} bytes ({comp})")

    if args.odin_tar:
        args.odin_tar.parent.mkdir(parents=True, exist_ok=True)
        with tarfile.open(args.odin_tar, "w", format=tarfile.USTAR_FORMAT) as tf:
            ti = tarfile.TarInfo("recovery.img")
            ti.size = len(out_bytes)
            ti.mode = 0o644
            tf.addfile(ti, io.BytesIO(bytes(out_bytes)))
        print(f"Wrote Odin tar: {args.odin_tar}")

    if args.verify:
        verify_packed_image(args.output, base, expect_fallback=not args.no_twrp_fallback, max_ramdisk=max_ramdisk)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
