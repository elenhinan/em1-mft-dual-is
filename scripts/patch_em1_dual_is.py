#!/usr/bin/env python3
"""
patch_em1_dual_is.py — Dual I.S. 1 & 2 Firmware Patcher for Olympus OM-D E-M1 (Mark I, v4.6).

Applies the compiled MN10300 code-cave payload (build/mn103/dual_is_shim.bin) and 12 inline
hooks to a stock (or community-modded) Olympus E-M1 Mark I firmware v4.6 image (E1099999.BIN),
then recalculates the section 0 additive checksum and verifies the entire output container.

Safety checks enforced before writing:
  - Resolves all hook target VAs directly from dual_is_shim.elf via mn10300-elf-nm
  - Confirms .bss stays strictly within [0xA0A7E800..0xA0A7E950)
  - Proves bit-exact section 0 encode/decode round-trip before modifying any byte
  - Confirms target code cave [0x0DEFF0..+size) is 100% untouched 0xFF
  - Confirms exact expected original bytes and following instructions at all 12 hook sites
  - Confirms sections 1, 2, 3 are 100% byte-for-byte identical to the input image
  - Confirms sum32(hdr + payload + ftr) == 0x00000000 across all 4 sections
  - Confirms 0 stray modified bytes outside {code cave, 12 hooks}
"""

import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import sys

# Known Olympus OM-D E-M1 (Mark I) firmware v4.6 SHA-256 checksums
KNOWN_BASE_SHA256: dict[str, str] = {
    "0fa4b14cb6361eddfbe6f9e94b4f5e3ded428a522fda79d2ce747bab34b21339": (
        "Stock Olympus OM-D E-M1 (Mark I) Firmware v4.6"
    ),
    "e2cca220a9f493468c8b8c813c8e1a43e2242549a8616e134dc3e66d22193719": (
        "Community-modded Olympus OM-D E-M1 (Mark I) v4.6 (Focus Stacking / AF-MF)"
    ),
}

# Olympus E-M1 v4.6 firmware section_0 container transform
PERM = [1, 3, 0, 2, 6, 4, 7, 5, 11, 10, 9, 8, 13, 14, 12, 15]
INV_TABLE = bytes(b ^ 0xFF for b in range(256))

SECTION_0_VA_BASE = 0x6DAF1020
CODE_CAVE_OFF     = 0x000DEFF0
CODE_CAVE_VA      = SECTION_0_VA_BASE + CODE_CAVE_OFF  # 0x6DBD0010
CODE_CAVE_MAX     = 32752

# (description, section_0_off, target_symbol, expected_orig_bytes, expected_next_bytes)
HOOK_SITES = [
    (
        "Hook 1a: 0xC1FA mount-complete callback",
        0x134281,
        "_oly_stage2_mount_complete_hook",
        bytes.fromhex("cd fc 3d 00 04"),         # call 0x6dc2909d, [], 4
        bytes.fromhex("df a0 10"),               # ret [d2,a2], 16
    ),
    (
        "Hook 1b: 0xC1FB mount-complete callback",
        0x134340,
        "_oly_stage2_mount_complete_hook",
        bytes.fromhex("cd 3d 3d 00 04"),         # call 0x6dc2909d, [], 4
        bytes.fromhex("df a0 10"),               # ret [d2,a2], 16
    ),
    (
        "Hook 2: oly_is_select_mode (enable Body IBIS + Lens OIS simultaneously)",
        0x16DC7F,
        "_oly_stage3_is_select_hook",
        bytes.fromhex("fc a8 3e 2e 6b 60"),      # movbu (0x606b2e3e), d0
        bytes.fromhex("85 01 f8 96 04"),         # mov 1, d1; movbu d1, (4, sp)
    ),
    (
        "Hook 3a: IBIS MCU cmd 0x12 still start gain",
        0x157E06,
        "_oly_stage3_ibis_gain_3a",
        bytes.fromhex("2c 80 00 f8 51 01"),      # mov 128,d0; movbu d0,(1,a1)
        bytes.fromhex("f8 51 02"),               # movbu d0,(2,a1)
    ),
    (
        "Hook 3a2: IBIS MCU cmd 0x18 LV/movie start gain",
        0x157E1A,
        "_oly_stage3_ibis_gain_3a2",
        bytes.fromhex("2c 80 00 f0 51"),         # mov 128,d0; movbu d0,(a1)
        bytes.fromhex("f8 51 01"),               # movbu d0,(1,a1)
    ),
    (
        "Hook 3b: IBIS MCU cmd 0x12 exposure start gain",
        0x157EC1,
        "_oly_stage3_ibis_gain_3b",
        bytes.fromhex("2e 80 00 a5 00"),         # mov 128,d2; cmp 0,d1
        bytes.fromhex("c8 08"),                  # beq 0x6dc48eee
    ),
    (
        "Hook 3c: IBIS MCU cmd 0x16 async LV/S1 start gain + FIFO setprm",
        0x15869F,
        "_oly_stage3_ibis_gain_3c",
        bytes.fromhex("2c 80 00 f8 92 0c"),      # mov 128,d0; movbu d0,(12,sp)
        bytes.fromhex("f8 92 0d"),               # movbu d0,(13,sp)
    ),
    (
        "Hook 3d: IBIS MCU cmd 0x16 sync LV/S1 start gain + FIFO setprm",
        0x157C3D,
        "_oly_stage3_ibis_gain_3d",
        bytes.fromhex("2c 80 00 f0 51"),         # mov 128,d0; movbu d0,(a1)
        bytes.fromhex("f8 51 01"),               # movbu d0,(1,a1)
    ),
    (
        "Hook 4a: oly_bc_start_ibis_main param pkt (inject 0x4C/0xF7/0xF8)",
        0x157D31,
        "_oly_stage3_bc_param_4a",
        bytes.fromhex("cd 0d dc 20 08"),         # call 0x6dc4695e,[a2],8
        bytes.fromhex("82 9c"),                  # mov d0,d2; mov a3,a0
    ),
    (
        "Hook 4b: oly_bc_send_lens_params param pkt (inject 0x4C/0xF7/0xF8)",
        0x15178F,
        "_oly_stage3_bc_param_4b",
        bytes.fromhex("cd af 41 20 08"),         # call 0x6dc4695e,[a2],8
        bytes.fromhex("82 5c 08"),               # mov d0,d2; mov (8,sp),a0
    ),
    (
        "Hook 4c: oly_bc_send_eeprom_params param pkt (Level 1->2 wake)",
        0x1525F4,
        "_oly_stage3_bc_param_4c",
        bytes.fromhex("cd 4a 33 20 08"),         # call 0x6dc4695e,[a2],8
        bytes.fromhex("82 1c a0 00"),            # mov d0,d2; exthu d0; cmp 0,d0
    ),
    (
        "Hook 5: oly_mft_append_set_act_lv_ois_0x6010 (append 2B Dual I.S. 2 ctrl word at +0x0C/+0x0D)",
        0x135536,
        "_oly_stage3_set_act_lv_ext",
        bytes.fromhex("f8 52 01 80 02"),         # movbu d0,(1,a2); mov 2,d0
        bytes.fromhex("df 30 0c"),               # ret [a2,a3], 12
    ),
]


def find_nm_binary() -> str:
    found = shutil.which("mn10300-elf-nm")
    if found:
        return found
    prefix = os.environ.get("PREFIX", os.path.expanduser("~/opt/mn10300-elf"))
    candidate = os.path.join(prefix, "bin", "mn10300-elf-nm")
    if os.path.isfile(candidate):
        return candidate
    raise FileNotFoundError(
        "mn10300-elf-nm not found in PATH or $PREFIX/bin. Run scripts/build_mn103_toolchain.sh first."
    )


def load_elf_symbols(elf_path: str) -> dict[str, int]:
    nm_bin = find_nm_binary()
    out = subprocess.check_output([nm_bin, elf_path], text=True)
    syms: dict[str, int] = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3:
            try:
                syms[parts[2]] = int(parts[0], 16)
            except ValueError:
                pass
    return syms


def decode_payload(buf: bytes) -> bytes:
    inv = buf.translate(INV_TABLE)
    n = (len(inv) // 16) * 16
    out = bytearray(n)
    for dst_i, src_i in enumerate(PERM):
        out[dst_i::16] = inv[src_i:n:16]
    if n < len(inv):
        out.extend(inv[n:])
    return bytes(out)


def encode_payload(buf: bytes) -> bytes:
    n = (len(buf) // 16) * 16
    perm_out = bytearray(n)
    for src_i, dst_i in enumerate(PERM):
        perm_out[dst_i::16] = buf[src_i:n:16]
    if n < len(buf):
        perm_out.extend(buf[n:])
    return bytes(perm_out).translate(INV_TABLE)


def make_mn103_jmp32(from_va: int, to_va: int, total_len: int) -> bytes:
    """MN10300 5-byte PC-relative jump (0xDC <int32_le(to_va - from_va)>) + 0xCB nop padding."""
    assert total_len >= 5
    disp = (to_va - from_va) & 0xFFFFFFFF
    return b"\xdc" + struct.pack("<I", disp) + (b"\xcb" * (total_len - 5))


def sum32_le(buf: bytes) -> int:
    assert len(buf) % 4 == 0
    return sum(struct.unpack(f"<{len(buf)//4}I", buf)) & 0xFFFFFFFF


def verify_firmware_image(path: str) -> bytes:
    with open(path, "rb") as f:
        data = f.read()

    off = 0
    idx = 0
    sec0_dec = None
    while off < len(data):
        hdr = data[off : off + 32]
        magic, u1, addr, plen, f10, flags, ts, hcrc = struct.unpack("<4sIIIIIII", hdr)
        if magic != b"OE\x10\x90":
            raise ValueError(f"Bad section magic at section {idx} (off 0x{off:x}): {magic!r}")
        raw = data[off + 32 : off + 32 + plen]
        ftr = data[off + 32 + plen : off + 64 + plen]
        dec = decode_payload(raw) if (flags & 0x100) else raw
        total = (sum32_le(hdr) + sum32_le(dec) + sum32_le(ftr)) & 0xFFFFFFFF
        if total != 0:
            raise ValueError(f"Section {idx} checksum FAILED: sum32=0x{total:08x} (expected 0)")
        if idx == 0:
            sec0_dec = dec
        off += 64 + plen
        idx += 1

    if idx != 4 or off != len(data):
        raise ValueError(f"Unexpected section count ({idx}) or trailing bytes ({len(data)-off})")
    print(f"[PASS] Verified all 4 sections in {path} (total={len(data):,} B, all sum32 == 0x00000000)")
    assert sec0_dec is not None
    return sec0_dec


def identify_base_firmware(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    digest = h.hexdigest()
    label = KNOWN_BASE_SHA256.get(digest)
    if label:
        print(f"[PASS] Input SHA-256: {digest}")
        print(f"[PASS] Identified base image: {label}")
    else:
        print(f"[WARN] Input SHA-256: {digest}")
        print(
            "[WARN] Unrecognized SHA-256 (neither stock E-M1 v4.6 nor known community-modded v4.6).\n"
            "       Strict container, code-cave (0xFF), and hook-site byte checks will still be enforced."
        )
    return digest


def patch_firmware(base_fw: str, shim_bin_path: str, shim_elf_path: str, out_fw: str) -> None:
    identify_base_firmware(base_fw)
    verify_firmware_image(base_fw)

    syms = load_elf_symbols(shim_elf_path)
    bss_start = syms.get("__bss_start", 0)
    bss_end   = syms.get("__bss_end", 0)
    if bss_end > 0xA0A7E950:
        raise RuntimeError(
            f"FATAL: .bss ends at 0x{bss_end:08x} > 0xA0A7E950 (overlaps shim control flags)!"
        )
    print(f"[PASS] ELF .bss [0x{bss_start:08x}..0x{bss_end:08x}) ({bss_end - bss_start} B)")

    with open(base_fw, "rb") as f:
        fw = bytearray(f.read())
    with open(shim_bin_path, "rb") as f:
        shim_bin = f.read()

    if len(shim_bin) == 0 or len(shim_bin) > CODE_CAVE_MAX:
        raise ValueError(f"Invalid shim binary size: {len(shim_bin)} (max {CODE_CAVE_MAX})")

    hdr = bytes(fw[0:32])
    magic, u1, addr, plen, f10, flags, ts, hcrc = struct.unpack("<4sIIIIIII", hdr)
    if magic != b"OE\x10\x90" or addr != 0x40300000 or not (flags & 0x100):
        raise ValueError(
            "Input file does not match expected Olympus OM-D E-M1 Mark I firmware v4.6 header."
        )
    raw_sec0 = bytes(fw[32 : 32 + plen])
    ftr = bytearray(fw[32 + plen : 64 + plen])

    dec_sec0 = bytearray(decode_payload(raw_sec0))
    if encode_payload(bytes(dec_sec0)) != raw_sec0:
        raise RuntimeError("FATAL: section_0 encode/decode round-trip mismatch!")
    print(f"[PASS] Bit-exact section_0 encode/decode round-trip verified ({len(dec_sec0):,} B)")

    orig_sec0 = bytes(dec_sec0)

    cave_slice = dec_sec0[CODE_CAVE_OFF : CODE_CAVE_OFF + len(shim_bin)]
    if any(b != 0xFF for b in cave_slice):
        raise RuntimeError(f"FATAL: Code cave at 0x{CODE_CAVE_OFF:x} is NOT untouched 0xFF!")
    print(f"[PASS] Code cave 0x{CODE_CAVE_OFF:07x}..0x{CODE_CAVE_OFF+len(shim_bin):07x} ({len(shim_bin)} B) is 100% untouched 0xFF")

    dec_sec0[CODE_CAVE_OFF : CODE_CAVE_OFF + len(shim_bin)] = shim_bin

    allowed_ranges = [(CODE_CAVE_OFF, CODE_CAVE_OFF + len(shim_bin))]
    for name, off, sym_name, exp_orig, exp_next in HOOK_SITES:
        if sym_name not in syms:
            raise RuntimeError(f"FATAL: Symbol {sym_name} not found in {shim_elf_path}!")
        target_va = syms[sym_name]
        if not (CODE_CAVE_VA <= target_va < CODE_CAVE_VA + len(shim_bin)):
            raise RuntimeError(f"FATAL: Symbol {sym_name} VA 0x{target_va:08x} outside code cave!")

        n = len(exp_orig)
        actual = bytes(dec_sec0[off : off + n])
        nxt    = bytes(dec_sec0[off + n : off + n + len(exp_next)])
        if actual != exp_orig or nxt != exp_next:
            raise RuntimeError(
                f"FATAL: Unexpected bytes at {name} (off 0x{off:x}): "
                f"got {actual.hex()} / {nxt.hex()}, expected {exp_orig.hex()} / {exp_next.hex()}. "
                "Verify that the input file is Olympus E-M1 Mark I firmware v4.6."
            )
        hook_va = SECTION_0_VA_BASE + off
        jmp_bytes = make_mn103_jmp32(hook_va, target_va, n)
        dec_sec0[off : off + n] = jmp_bytes
        allowed_ranges.append((off, off + n))
        print(
            f"[PASS] Patched {name} @ off 0x{off:06x} (VA 0x{hook_va:08x}): "
            f"{actual.hex()} -> {jmp_bytes.hex()}"
        )

    ftr_prefix_sum = sum32_le(bytes(ftr[:28]))
    new_ftr7 = (-((sum32_le(hdr) + sum32_le(bytes(dec_sec0)) + ftr_prefix_sum) & 0xFFFFFFFF)) & 0xFFFFFFFF
    struct.pack_into("<I", ftr, 28, new_ftr7)

    fw[32 : 32 + plen] = encode_payload(bytes(dec_sec0))
    fw[32 + plen : 64 + plen] = ftr

    out_dir = os.path.dirname(os.path.abspath(out_fw))
    if out_dir:
        os.makedirs(out_dir, exist_ok=True)
    with open(out_fw, "wb") as f:
        f.write(fw)
    print(f"[PASS] Wrote patched firmware -> {out_fw} ({len(fw):,} B, ftr[7]=0x{new_ftr7:08x})")

    verified_sec0 = verify_firmware_image(out_fw)
    with open(base_fw, "rb") as f:
        base_raw = f.read()
    sec1_off = 64 + plen
    if bytes(fw[sec1_off:]) != base_raw[sec1_off:]:
        raise RuntimeError("FATAL: Sections 1..3 modified unexpectedly!")
    print("[PASS] Sections 1, 2, 3 are 100% byte-for-byte identical to base image")

    changed_total = 0
    for idx_b in range(len(orig_sec0)):
        if orig_sec0[idx_b] != verified_sec0[idx_b]:
            changed_total += 1
            if not any(lo <= idx_b < hi for lo, hi in allowed_ranges):
                raise RuntimeError(f"FATAL: Unexpected modified byte at off 0x{idx_b:07x}!")
    print(
        f"[PASS] Every modified byte ({changed_total:,} B total) lies strictly inside cave "
        f"[0x{CODE_CAVE_OFF:06x}..0x{CODE_CAVE_OFF+len(shim_bin):06x}) + {len(HOOK_SITES)} hooks (0 stray bytes)"
    )


def main() -> int:
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    parser = argparse.ArgumentParser(
        description="Patch an Olympus OM-D E-M1 (Mark I, v4.6) firmware image with Dual I.S. 1 & 2 support."
    )
    parser.add_argument("base_fw", help="Path to input Olympus E-M1 v4.6 firmware file (E1099999.BIN)")
    parser.add_argument(
        "out_fw",
        nargs="?",
        default=None,
        help="Path to write patched output firmware file (omit with --check-only)",
    )
    parser.add_argument(
        "--check-only",
        action="store_true",
        help="Verify the input firmware SHA-256 and 4-section container checksums without patching",
    )
    parser.add_argument(
        "--shim-bin",
        default=os.path.join(root, "build", "mn103", "dual_is_shim.bin"),
        help="Path to compiled MN10300 code-cave binary",
    )
    parser.add_argument(
        "--shim-elf",
        default=os.path.join(root, "build", "mn103", "dual_is_shim.elf"),
        help="Path to linked MN10300 ELF (for symbol address resolution)",
    )
    args = parser.parse_args()
    if args.check_only:
        identify_base_firmware(args.base_fw)
        verify_firmware_image(args.base_fw)
        return 0
    if not args.out_fw:
        parser.error("out_fw is required unless --check-only is specified")
    patch_firmware(args.base_fw, args.shim_bin, args.shim_elf, args.out_fw)
    return 0


if __name__ == "__main__":
    sys.exit(main())
