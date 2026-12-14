#!/usr/bin/env python3
"""Add or check an @loader_path/XeAV1Loader Mach-O load command in AppleIntelTGLGraphicsMTLDriver."""
import argparse
import pathlib
import struct
import sys

LOADER_NAME = b"@loader_path/XeAV1Ldr"
MH_MAGIC_64 = 0xFEEDFACF
LC_SEGMENT_64 = 0x19
LC_LOAD_DYLIB = 0xC
LC_LOAD_WEAK_DYLIB = 0x80000018


def patch_macho(src: pathlib.Path, dst: pathlib.Path, strong: bool = False) -> int:
    data = bytearray(src.read_bytes())
    if len(data) < 32:
        sys.exit(f"error: {src} too small for Mach-O 64 header")

    magic, _cpu, _sub, _ft, ncmds, sizeofcmds, _flags, _res = struct.unpack_from("<IiiIIIII", data, 0)
    if magic != MH_MAGIC_64:
        sys.exit(f"error: {src} is not a 64-bit Mach-O (magic=0x{magic:08x})")

    cmd_end = 32 + sizeofcmds
    offset = 32
    min_sec_offset = len(data)

    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, offset)
        if cmd in (LC_LOAD_DYLIB, LC_LOAD_WEAK_DYLIB):
            name_bytes = data[offset + 24 : offset + cmdsize]
            if LOADER_NAME in name_bytes:
                if dst != src:
                    dst.write_bytes(data)
                print(f"already present: {LOADER_NAME.decode()} in {dst}")
                return 0
        elif cmd == LC_SEGMENT_64:
            nsects = struct.unpack_from("<I", data, offset + 64)[0]
            for k in range(nsects):
                sec_off = struct.unpack_from("<I", data, offset + 72 + 80 * k + 48)[0]
                if sec_off:
                    min_sec_offset = min(min_sec_offset, sec_off)
        offset += cmdsize

    need = (24 + len(LOADER_NAME) + 1 + 7) & ~7
    if cmd_end + need > min_sec_offset or any(data[cmd_end : cmd_end + need]):
        avail = min_sec_offset - cmd_end
        sys.exit(f"error: insufficient Mach-O header pad ({avail} bytes available, need {need})")

    cmd_type = LC_LOAD_DYLIB if strong else LC_LOAD_WEAK_DYLIB
    lc = struct.pack("<IIIIII", cmd_type, need, 24, 2, 0x00010000, 0x00010000) + LOADER_NAME
    lc += b"\x00" * (need - len(lc))
    data[cmd_end : cmd_end + need] = lc
    struct.pack_into("<II", data, 16, ncmds + 1, sizeofcmds + need)

    dst.write_bytes(data)
    mode = "LC_LOAD_DYLIB" if strong else "LC_LOAD_WEAK_DYLIB"
    print(f"patched {dst}: {mode} {LOADER_NAME.decode()} at 0x{cmd_end:x} ({need} bytes)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("input", type=pathlib.Path)
    ap.add_argument("output", type=pathlib.Path)
    ap.add_argument("--strong", action="store_true", help="Use LC_LOAD_DYLIB instead of LC_LOAD_WEAK_DYLIB")
    args = ap.parse_args()
    return patch_macho(args.input, args.output, strong=args.strong)


if __name__ == "__main__":
    raise SystemExit(main())
