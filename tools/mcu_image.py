#!/usr/bin/env python3
"""Pack a raw GD32F303 application into a Behringer/Midas MCU update image.

The on-wire ("cipher") image is the app padded to whole 2 KB flash blocks
(stock: 0x3000 = blocks 4..9; the bootloader accepts blocks 4..0x7F, i.e. up to
0x3E000 = 248 KB on the 256 KB GD32F303). It is XOR-masked and carries a header
in the four reserved Cortex-M vector slots:

    0x00  SP          (vector table, from the app)
    0x04  Reset       (vector table, from the app)
    ...
    0x1C  tag         ASCII model word, e.g. "S32 " = 0x20323353   (reserved slot)
    0x20  len         extent in bytes that the CRC covers           (reserved slot)
    0x24  crc         STM32-CRC32 over the image (see mcu_crc)       (reserved slot)
    0x28  marker      0x5a547962 = "byTZ", constant for all models   (reserved slot)
    0x2C  SVCall...   (vector table continues)

CRC (confirmed against all five stock plain images, incl. S32 chk=0xbf0a4282):
non-reflected STM32 CRC32 (poly 0x04c11db7, init 0xffffffff, no final xor), fed
little-endian words over:  image[0x00:0x20] + tag + marker + image[0x28:end],
where end = round-up-to-4(len).  Tag and marker are each counted twice (once as
image content at 0x1c/0x28, once as the injected constant); len@0x20 and crc@0x24
are not counted.

XOR mask: cipher[i] = plain[i] ^ key[(i % 2048) % len(key)], the key
restarting at every 2 KB flash block (matches decode_mcu.py / flash2k). Key
and its length are per model: S32 160 bytes, DL32 48 bytes.

Usage:
    mcu_image.py pack   app.bin key.bin out_cipher.bin [--tag "S32 "] [--plain out_plain.bin]
    mcu_image.py verify cipher.bin                      # decode + check CRC
    mcu_image.py selftest mcu_plain.bin mcu_xorkey.bin mcubin.bin
"""
import argparse
import struct
import sys

BLOCK = 2048
APP_BASE = 0x08002000
MAX_IMAGE = (0x7F - 4 + 1) * BLOCK   # blocks 4..0x7F accepted by the bootloader
MARKER = 0x5a547962  # "byTZ", same for S16/S32/DL16/DL32/SD
TAG_OFF, LEN_OFF, CRC_OFF, MARK_OFF = 0x1C, 0x20, 0x24, 0x28


def mcu_crc(image: bytes, tag_word: int, marker_word: int = MARKER) -> int:
    extent, = struct.unpack_from("<I", image, LEN_OFF)
    end = (extent + 3) & ~3
    if not 0x2C <= extent <= end <= len(image):
        raise ValueError(f"bad extent={extent:#x} end={end:#x} len={len(image):#x}")
    data = image[:0x20] + struct.pack("<II", tag_word, marker_word) + image[0x28:end]
    crc = 0xFFFFFFFF
    for (word,) in struct.iter_unpack("<I", data):
        crc ^= word
        for _ in range(32):
            poly = 0x04C11DB7 if crc & 0x80000000 else 0
            crc = ((crc << 1) ^ poly) & 0xFFFFFFFF
    return crc


def xor_mask(data: bytes, key: bytes) -> bytes:
    """The key file is exactly one period (S32: 160 bytes, DL32: 48)."""
    return bytes(b ^ key[(i % BLOCK) % len(key)] for i, b in enumerate(data))


def build_plain(app: bytes, tag: bytes) -> bytes:
    if len(app) > MAX_IMAGE:
        sys.exit(f"app is {len(app):#x} bytes, exceeds the app area {MAX_IMAGE:#x}")
    size = (len(app) + BLOCK - 1) // BLOCK * BLOCK
    sp, reset = struct.unpack_from("<II", app, 0)
    if sp >> 24 != 0x20:
        sys.exit(f"sanity: SP={sp:#010x} is not in SRAM (0x20xxxxxx)")
    if not APP_BASE <= reset < APP_BASE + len(app):
        sys.exit(f"sanity: Reset={reset:#010x} not inside the app image")
    if len(tag) < 4:
        tag = tag.ljust(4, b" ")   # stock tags "S32 "/"S16 "/"SDX " are 3+space
    if len(tag) != 4:
        sys.exit(f"tag must be <= 4 bytes, got {tag!r}")

    # extent the CRC covers; the bootloader requires 0x100 <= len <= 0x7E000
    content_end = max((len(app) + 3) & ~3, 0x100)
    img = bytearray(app) + bytes(size - len(app))
    struct.pack_into("<I", img, TAG_OFF, struct.unpack("<I", tag)[0])
    struct.pack_into("<I", img, LEN_OFF, content_end)
    struct.pack_into("<I", img, MARK_OFF, MARKER)
    tag_word = struct.unpack("<I", tag)[0]
    crc = mcu_crc(img, tag_word)
    struct.pack_into("<I", img, CRC_OFF, crc)
    assert mcu_crc(img, tag_word) == struct.unpack_from("<I", img, CRC_OFF)[0]
    return bytes(img)


def cmd_pack(a):
    app = open(a.app, "rb").read()
    key = open(a.key, "rb").read()
    if not key:
        sys.exit(f"{a.key}: empty key")
    tag = a.tag.encode("latin-1").ljust(4, b" ")
    plain = build_plain(app, tag)
    cipher = xor_mask(plain, key)

    # round-trip: decode must reproduce the plain image and its CRC must verify
    assert xor_mask(cipher, key) == plain, "round-trip XOR failed"
    tag_word = struct.unpack("<I", tag)[0]
    assert mcu_crc(plain, tag_word) == struct.unpack_from("<I", plain, CRC_OFF)[0]

    open(a.out, "wb").write(cipher)
    if a.plain:
        open(a.plain, "wb").write(plain)
    length, chk = struct.unpack_from("<II", plain, LEN_OFF)
    print(f"ok: tag={tag!r} len={length:#x} crc={chk:#010x} "
          f"app={len(app):#x} -> cipher {a.out} ({len(cipher):#x} B)  [round-trip verified]")


def cmd_verify(a):
    # cipher cannot be checked without the key; this verifies an already-plain image
    img = open(a.image, "rb").read()
    tag = img[TAG_OFF:TAG_OFF + 4]
    stored = struct.unpack_from("<I", img, CRC_OFF)[0]
    calc = mcu_crc(img, struct.unpack("<I", tag)[0])
    ok = calc == stored
    print(f"{a.image}: tag={tag!r} stored={stored:#010x} calc={calc:#010x} "
          f"-> {'OK' if ok else 'MISMATCH'}")
    sys.exit(0 if ok else 1)


def cmd_selftest(a):
    plain = open(a.plain, "rb").read()
    key = open(a.key, "rb").read()
    cipher = open(a.cipher, "rb").read()
    reenc = xor_mask(plain, key)
    ok_xor = reenc == cipher
    tag = plain[TAG_OFF:TAG_OFF + 4]
    ok_crc = mcu_crc(plain, struct.unpack("<I", tag)[0]) == struct.unpack_from("<I", plain, CRC_OFF)[0]
    print(f"re-encode == stock cipher: {ok_xor}")
    print(f"CRC of stock plain checks: {ok_crc}  (tag={tag!r})")
    sys.exit(0 if (ok_xor and ok_crc) else 1)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    sp = sub.add_parser("pack"); sp.set_defaults(fn=cmd_pack)
    sp.add_argument("app"); sp.add_argument("key"); sp.add_argument("out")
    sp.add_argument("--tag", default="S32 "); sp.add_argument("--plain")

    sv = sub.add_parser("verify"); sv.set_defaults(fn=cmd_verify)
    sv.add_argument("image")

    st = sub.add_parser("selftest"); st.set_defaults(fn=cmd_selftest)
    st.add_argument("plain"); st.add_argument("key"); st.add_argument("cipher")

    a = p.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
