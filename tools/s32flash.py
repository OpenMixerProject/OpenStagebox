#!/usr/bin/env python3
"""Flash an MCU application image into a Behringer S32 / Midas DL32 (GD32F303)
through the stock USB-HID bootloader. Homebrew replacement for the MCU half of
Behringer_S32_Firmware_3.1-20250714.exe (protocol from s32update_disasm.txt).

Only application blocks are written: block n -> 0x08000000 + n*0x800, starting
at block 4 (0x08002000), as many blocks as the image has. The bootloader
accepts blocks 4..0x7F (up to 248 KB on the 256 KB GD32F303) and itself
rejects 0..3, so it cannot be overwritten; FPGA blocks (0x1000..0x11FF, external
SPI flash) are never sent. The stock app can always be restored with
    s32flash.py flash .../mcubin.bin
(boot with USB plugged in: the bootloader checks USB before starting the app).

Protocol (all reports 63 bytes payload, no report ID):
  host -> dev   'F' '*' blkLo blkHi chunk data[57]       chunk = 0..35
                36 chunks carry 2052 bytes = block[2048] + cksum16 LE + 0x0000
  dev  -> host  'F' '+' blkLo blkHi ...                  block accepted
  host -> dev   'F' '*' 'G' 0x00 0xFF                    finish ("go"), no reply
Timing as in the stock tool: write 3x200 ms, read 3x2 s, 4 attempts per block.

Backends: Linux hidraw (no dependencies, default on Linux) or the `hid`
module from cython-hidapi (pip install hidapi) on other platforms.

FPGA bitstreams (subcommand `fpga`) go to update blocks 0x1000.. = the
external SPI flash the ECP5 boots from, in the stock updater's format:
big-endian length word + raw .bit, not XOR-masked. The bootloader holds the
FPGA in reset (PROGRAMN = PC13 low) meanwhile, so any bitstream can be
replaced; restore the stock one with
    s32flash.py fpga .../l_fpgabin.bin

Usage:
    s32flash.py list
    s32flash.py start                        # leave the updater, start the app
    s32flash.py fpga  design.bit [--no-go]
    s32flash.py dump  image.bin              # show what would be sent, no device
    s32flash.py flash image.bin [--no-go] [--wait 30] [--tag "S32 "] [--key ...]
"""
import argparse
import glob
import os
import select
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mcu_image  # noqa: E402  (CRC + XOR helpers, same directory)

VID = 0x1397
PIDS = (0x00D6, 0x00F7,       # S32 / DL32: Spartan-3A, ECP5
        0x00D2, 0x00F6)       # S16 (from its updater; 0x00D2 is also in the bootloader descriptor)
BLOCK = 0x800
WIRE_BLOCK = 0x804            # block + checksum + 2 pad bytes
CHUNK = 57
NCHUNKS = WIRE_BLOCK // CHUNK  # 36
REPORT = 63                   # payload bytes per report; confirmed by the device's
                              # report descriptor (vendor page 0xFFA0, no report ID,
                              # 63-byte input + output reports)
APP_FIRST_BLOCK = 4
APP_LAST_BLOCK = 0x7F         # highest internal-flash block the bootloader accepts
APP_BASE = 0x08000000 + APP_FIRST_BLOCK * BLOCK
DEFAULT_KEY = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "s32_mcu_xorkey.bin")


# --------------------------------------------------------------------------
# protocol
# --------------------------------------------------------------------------
def block_checksum(data: bytes) -> int:
    """16-bit checksum of one 2 KB block, transcribed from _flash2k."""
    s = 0
    for i, b in enumerate(data[:BLOCK]):
        if s & 0x8000:
            t = (i ^ s) << 1
        else:
            t = ((~(i ^ s)) << 1) + 1
        s = (t + b) & 0xFFFF
    return s


def block_reports(blk: int, data: bytes):
    """Yield the 36 HID OUT payloads for one 2 KB block."""
    assert len(data) == BLOCK
    wire = data + struct.pack("<H", block_checksum(data)) + b"\0\0"
    for c in range(NCHUNKS):
        rep = bytes([0x46, 0x2A, blk & 0xFF, (blk >> 8) & 0xFF, c]) \
            + wire[c * CHUNK:(c + 1) * CHUNK]
        yield rep.ljust(REPORT, b"\0")


def go_report() -> bytes:
    return bytes([0x46, 0x2A, 0x47, 0x00, 0xFF]).ljust(REPORT, b"\0")


def is_ack(resp: bytes, blk: int) -> bool:
    want = bytes([0x46, 0x2B, blk & 0xFF, (blk >> 8) & 0xFF])
    # tolerate a leading report-ID byte depending on backend
    return resp[:4] == want or resp[1:5] == want


# --------------------------------------------------------------------------
# HID backends
# --------------------------------------------------------------------------
class HidrawDev:
    def __init__(self, path):
        self.path = path
        self.fd = os.open(path, os.O_RDWR)

    def write(self, payload: bytes, timeout=0.2) -> bool:
        _, w, _ = select.select([], [self.fd], [], timeout)
        if not w:
            return False
        return os.write(self.fd, b"\0" + payload) == len(payload) + 1

    def read(self, timeout=2.0):
        r, _, _ = select.select([self.fd], [], [], timeout)
        if not r:
            return None
        return os.read(self.fd, 64)

    def drain(self):
        while self.read(0) is not None:
            pass

    def close(self):
        os.close(self.fd)


class HidapiDev:
    def __init__(self, path):
        import hid
        self.h = hid.device()
        self.h.open_path(path)

    def write(self, payload: bytes, timeout=0.2) -> bool:
        return self.h.write(b"\0" + payload) > 0

    def read(self, timeout=2.0):
        data = self.h.read(64, int(timeout * 1000))
        return bytes(data) if data else None

    def drain(self):
        while self.read(0.0):
            pass

    def close(self):
        self.h.close()


def find_devices():
    """Return [(backend_cls, path, description, pid)] for matching VID/PIDs."""
    found = []
    if sys.platform.startswith("linux"):
        for node in sorted(glob.glob("/sys/class/hidraw/hidraw*")):
            try:
                uevent = open(os.path.join(node, "device", "uevent")).read()
            except OSError:
                continue
            info = dict(l.split("=", 1) for l in uevent.splitlines() if "=" in l)
            try:
                _bus, vid, pid = (int(x, 16) for x in info.get("HID_ID", "").split(":"))
            except ValueError:
                continue
            if vid == VID and pid in PIDS:
                found.append((HidrawDev, "/dev/" + os.path.basename(node),
                              f"{vid:04x}:{pid:04x} {info.get('HID_NAME', '')}", pid))
        return found
    try:
        import hid
    except ImportError:
        sys.exit("no hidraw on this platform; install cython-hidapi: pip install hidapi")
    for d in hid.enumerate(VID, 0):
        if d["product_id"] in PIDS:
            found.append((HidapiDev, d["path"],
                          f"{VID:04x}:{d['product_id']:04x} {d.get('product_string', '')}",
                          d["product_id"]))
    return found


def open_device(wait: float):
    deadline = time.monotonic() + wait
    announced = False
    while True:
        devs = find_devices()
        if devs:
            if len(devs) > 1:
                print("warning: several matching devices, using the first:")
                for _, p, desc, _pid in devs:
                    print(f"   {p}  {desc}")
            cls, path, desc, pid = devs[0]
            print(f"device: {path}  {desc}")
            try:
                dev = cls(path)
                dev.pid = pid
                return dev
            except PermissionError:
                sys.exit(f"permission denied on {path} - install tools/99-behringer-update.rules "
                         "(see header) or run once with sudo")
        if time.monotonic() >= deadline:
            sys.exit(f"no update-mode device (VID {VID:04x}, PID "
                     + "/".join(f"{p:04x}" for p in PIDS) + ") found")
        if not announced:
            print(f"waiting up to {wait:.0f} s for the bootloader to enumerate ...")
            announced = True
        time.sleep(0.25)


# --------------------------------------------------------------------------
# image checks
# --------------------------------------------------------------------------
def load_and_check(path, key_path, tag, force):
    cipher = open(path, "rb").read()
    nblocks = len(cipher) // BLOCK
    max_blocks = APP_LAST_BLOCK - APP_FIRST_BLOCK + 1
    if len(cipher) % BLOCK or not 1 <= nblocks <= max_blocks:
        sys.exit(f"{path}: {len(cipher):#x} bytes - must be 1..{max_blocks} whole "
                 f"{BLOCK:#x}-byte blocks")
    key = open(key_path, "rb").read()
    plain = mcu_image.xor_mask(cipher, key)

    problems = []
    sp, reset = struct.unpack_from("<II", plain, 0)
    if sp >> 24 != 0x20:
        problems.append(f"SP {sp:#010x} not in SRAM")
    if not APP_BASE <= reset < APP_BASE + len(cipher):
        problems.append(f"Reset {reset:#010x} outside the image")
    img_tag = plain[mcu_image.TAG_OFF:mcu_image.TAG_OFF + 4]
    want_tag = tag.encode("latin-1").ljust(4, b" ")
    if img_tag != want_tag:
        problems.append(f"model tag {img_tag!r} != expected {want_tag!r}")
    stored = struct.unpack_from("<I", plain, mcu_image.CRC_OFF)[0]
    try:
        calc = mcu_image.mcu_crc(plain, struct.unpack("<I", img_tag)[0])
    except ValueError as e:
        calc = None
        problems.append(str(e))
    if calc != stored:
        problems.append(f"header CRC stored {stored:#010x} != calc "
                        f"{calc if calc is None else hex(calc)}")

    print(f"image: {path}  {len(cipher) // 1024} KB = blocks {APP_FIRST_BLOCK}.."
          f"{APP_FIRST_BLOCK + nblocks - 1}  tag={img_tag!r} SP={sp:#010x} "
          f"Reset={reset:#010x} crc={stored:#010x} {'OK' if not problems else 'BAD'}")
    if problems:
        for p in problems:
            print(f"  ! {p}")
        if not force:
            sys.exit("refusing to flash (wrong key for this image? use --force only if you know why)")
    return cipher


# --------------------------------------------------------------------------
# commands
# --------------------------------------------------------------------------
def flash_block(dev, blk, data) -> bool:
    reports = list(block_reports(blk, data))
    for attempt in range(4):
        dev.drain()
        sent = 0
        for rep in reports:
            if not any(dev.write(rep) for _ in range(3)):
                break
            sent += 1
        if sent < NCHUNKS:
            print(f"  block {blk}: write stalled at chunk {sent}, retry {attempt + 1}/4")
            continue
        for _ in range(3):
            resp = dev.read(2.0)
            if resp is None:
                continue
            if is_ack(resp, blk):
                return True
            print(f"  block {blk}: unexpected reply {resp[:8].hex()}")
            break
        else:
            print(f"  block {blk}: no reply, retry {attempt + 1}/4")
    return False


def cmd_flash(a):
    cipher = load_and_check(a.image, a.key, a.tag, a.force)
    dev = open_device(a.wait)
    try:
        nblocks = len(cipher) // BLOCK
        t0 = time.monotonic()
        for n in range(nblocks):
            blk = APP_FIRST_BLOCK + n
            addr = 0x08000000 + blk * BLOCK
            data = cipher[n * BLOCK:(n + 1) * BLOCK]
            print(f"block {blk:3d}/{APP_FIRST_BLOCK + nblocks - 1} -> {addr:#010x} "
                  f"cksum {block_checksum(data):#06x} ...", end=" ", flush=True)
            if not flash_block(dev, blk, data):
                print("FAILED")
                sys.exit("flashing aborted; the app is now incomplete - power-cycle with "
                         "USB plugged in and rerun (the bootloader checks USB first)")
            print("ok")
        print(f"{nblocks} blocks in {time.monotonic() - t0:.1f} s")
        if a.no_go:
            print("done (finish command not sent, --no-go)")
        else:
            dev.write(go_report())
            print("done, finish command sent - the box should start the new app")
    finally:
        dev.close()


def cmd_dump(a):
    cipher = load_and_check(a.image, a.key, a.tag, force=True)
    for n in range(len(cipher) // BLOCK):
        blk = APP_FIRST_BLOCK + n
        data = cipher[n * BLOCK:(n + 1) * BLOCK]
        reps = list(block_reports(blk, data))
        print(f"block {blk}: cksum {block_checksum(data):#06x}, {len(reps)} reports")
        for i in (0, NCHUNKS - 1):
            print(f"   [{i:2d}] {reps[i].hex()}")
    print(f"finish: {go_report()[:8].hex()}...")


# --------------------------------------------------------------------------
# FPGA bitstream (external SPI flash, blocks 0x1000..0x11FF)
# --------------------------------------------------------------------------
FPGA_FIRST_BLOCK = 0x1000
FPGA_LAST_BLOCK = 0x11FF          # bootloader dispatcher limit -> 1 MB
PID_ECP5 = 0x00F7                 # stock updater sends l_fpgabin (ECP5) here,
                                  # fpgabin (Spartan-3A) to PID 0x00D6
ECP5_IDCODES = {0x41111043: "LFE5U-25F"}


def load_fpga_bitstream(path, force):
    """Return the on-flash image: 4-byte big-endian length + bitstream, as the
    stock updater writes it (_main: first block = len BE32 + 0x7FC bytes)."""
    bit = open(path, "rb").read()
    pre = bit.find(b"\xff\xff\xbd\xb3")
    vid = bit.find(b"\xe2\x00\x00\x00", pre) if pre >= 0 else -1
    idcode = int.from_bytes(bit[vid + 4:vid + 8], "big") if vid >= 0 else None
    wire = len(bit).to_bytes(4, "big") + bit
    nblocks = -(-len(wire) // BLOCK)
    max_blocks = FPGA_LAST_BLOCK - FPGA_FIRST_BLOCK + 1
    problems = []
    if pre < 0:
        problems.append("no ECP5 preamble FFFFBDB3")
    if idcode not in ECP5_IDCODES:
        problems.append(f"IDCODE {idcode if idcode is None else hex(idcode)} is not "
                        + "/".join(f"{k:#010x} ({v})" for k, v in ECP5_IDCODES.items()))
    if nblocks > max_blocks:
        problems.append(f"{len(wire):#x} bytes exceed {max_blocks} blocks")
    print(f"bitstream: {path}  {len(bit)} bytes = blocks {FPGA_FIRST_BLOCK:#x}.."
          f"{FPGA_FIRST_BLOCK + nblocks - 1:#x}  IDCODE "
          f"{'-' if idcode is None else f'{idcode:#010x}'} "
          f"{ECP5_IDCODES.get(idcode, '?')}  {'OK' if not problems else 'BAD'}")
    if problems:
        for p in problems:
            print(f"  ! {p}")
        if not force:
            sys.exit("refusing to flash")
    return wire + b"\xff" * (nblocks * BLOCK - len(wire))


def cmd_fpga(a):
    image = load_fpga_bitstream(a.bitstream, a.force)
    dev = open_device(a.wait)
    try:
        if dev.pid != PID_ECP5 and not a.force:
            sys.exit(f"device PID {dev.pid:#06x} is not the ECP5 variant ({PID_ECP5:#06x}) - "
                     "refusing to write an ECP5 bitstream")
        print("note: the FPGA is held in reset by the bootloader (PROGRAMN low) while "
              "its SPI flash is rewritten")
        nblocks = len(image) // BLOCK
        t0 = time.monotonic()
        for n in range(nblocks):
            blk = FPGA_FIRST_BLOCK + n
            data = image[n * BLOCK:(n + 1) * BLOCK]
            print(f"block {blk:#x}/{FPGA_FIRST_BLOCK + nblocks - 1:#x} -> spi {n * BLOCK:#08x} "
                  f"cksum {block_checksum(data):#06x} ...", end=" ", flush=True)
            if not flash_block(dev, blk, data):
                print("FAILED")
                sys.exit("aborted; the FPGA flash is incomplete - rerun, or restore the stock "
                         "bitstream (the bootloader keeps working without a valid FPGA)")
            print("ok")
        print(f"{nblocks} blocks in {time.monotonic() - t0:.1f} s")
        if a.no_go:
            print("done (finish command not sent, --no-go)")
        else:
            dev.write(go_report())
            print("done, finish command sent - the app will load the new bitstream")
    finally:
        dev.close()


def cmd_start(a):
    dev = open_device(a.wait)
    try:
        dev.write(go_report())
        print("finish command sent - the box should start the app")
    finally:
        dev.close()


def cmd_list(_a):
    devs = find_devices()
    if not devs:
        print("no update-mode device found")
    for _, path, desc, _pid in devs:
        print(f"{path}  {desc}")


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list").set_defaults(fn=cmd_list)
    for name, fn in (("flash", cmd_flash), ("dump", cmd_dump)):
        s = sub.add_parser(name)
        s.set_defaults(fn=fn)
        s.add_argument("image", help="XOR-masked app image, whole 2 KB blocks (*_mcu.bin, stock mcubin.bin)")
        s.add_argument("--key", default=DEFAULT_KEY, help="XOR key of the model (default: S32 key)")
        s.add_argument("--tag", default="S32 ", help="expected model tag in the image header")
        if name == "flash":
            s.add_argument("--wait", type=float, default=30, help="seconds to wait for the device")
            s.add_argument("--no-go", action="store_true", help="do not send the finish command")
            s.add_argument("--force", action="store_true", help="flash even if the image checks fail")
    s = sub.add_parser("fpga", help="write an ECP5 bitstream (.bit) to the FPGA's SPI flash")
    s.set_defaults(fn=cmd_fpga)
    s.add_argument("bitstream", help="Lattice .bit (own design, or stock l_fpgabin.bin to restore)")
    s.add_argument("--wait", type=float, default=30, help="seconds to wait for the device")
    s.add_argument("--no-go", action="store_true", help="do not send the finish command")
    s.add_argument("--force", action="store_true", help="skip IDCODE / device variant checks")
    s = sub.add_parser("start", help="leave the updater and start the app (box powered on with USB plugged in)")
    s.set_defaults(fn=cmd_start)
    s.add_argument("--wait", type=float, default=30, help="seconds to wait for the device")
    a = p.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
