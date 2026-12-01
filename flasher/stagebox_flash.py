"""Flash a matched pair from an approved Behringer S16/S32 USB updater."""

import argparse
import sys
from contextlib import contextmanager
from hashlib import sha256
from pathlib import Path, PurePosixPath
from zipfile import BadZipFile, ZipFile

from stagebox_usb import REPORT_SIZE, open_device

VID = 0x1397
# Bootloader PID -> model, FPGA variant, EXE offset, declared FPGA byte count.
TARGETS = {
    0x00D2: ("S16", "Xilinx", 0x8060, 0x7C838),
    0x00F6: ("S16", "Lattice", 0x848A0, 0x8E422),
    0x00D6: ("S32", "Xilinx", 0x8060, 0x7CF08),
    0x00F7: ("S32", "Lattice", 0x84F80, 0x8E423),
}
# Exact stock v3.1 EXE -> model, MCU EXE offset, MCU byte count.
PACKAGES = {
    "f85e7e69305986840111a618091d78e226caaf893bda675f25fa0c8d9b602d18":
        ("S16", 0x112CE0, 0x4000),
    "e3bf63f05699671a07383f120619357a30a324ae0cc7e6fc68f528fa1dc659b3":
        ("S32", 0x1133C0, 0x3000),
}

PAGE_SIZE = 2048
FRAGMENT_SIZE = 57
RESTART = bytes.fromhex("46 2a 47 00 ff").ljust(REPORT_SIZE, b"\0")


class FlashError(Exception):
    pass


def read_package(path):
    # Bound the uncompressed input and never extract files or execute the EXE.
    limit = 2 * 1024 * 1024
    if path.suffix.lower() == ".zip":
        with ZipFile(path) as archive:
            entries = [entry for entry in archive.infolist()
                       if not entry.is_dir() and entry.filename.lower().endswith(".exe")
                       and not PurePosixPath(entry.filename).name.startswith("._")
                       and "__MACOSX" not in PurePosixPath(entry.filename).parts]
            if len(entries) != 1:
                raise FlashError("ZIP must contain exactly one updater EXE.")
            with archive.open(entries[0]) as stream:
                data = stream.read(limit + 1)
    else:
        with path.open("rb") as stream:
            data = stream.read(limit + 1)
    package = PACKAGES.get(sha256(data).hexdigest())
    if package is None:
        raise FlashError("Unrecognized updater. Use an unmodified, supported stock v3.1 package.")
    return package, data


def require_target(pid, marker, expected_model):
    # Match the stock updater's indexed USB string check, not the product name.
    if not marker or not marker.startswith("FW"):
        raise FlashError("USB string #4 does not identify the FW bootloader. No data written.")
    model, variant, _, _ = TARGETS[pid]
    if expected_model is not None and model != expected_model:
        raise FlashError(f"Detected {model} {variant}, but the package is for {expected_model}.")


@contextmanager
def open_target(writing, expected_model):
    """Yield PID and report I/O bound to a single verified USB handle."""
    with open_device(VID, TARGETS) as device:
        require_target(device.pid, device.bootloader_marker(), expected_model)
        if writing:
            device.prepare()
            require_target(device.pid, device.bootloader_marker(), expected_model)
        yield device.pid, device.write, device.read


def matched_images(pid, mcu_offset, mcu_size, data):
    _, _, fpga_offset, fpga_size = TARGETS[pid]
    # Do not copy the trailing bytes of the next EXE array, as the stock
    # updater's fixed-size reads do. The FPGA length excludes final padding.
    fpga = fpga_size.to_bytes(4, "big") + data[fpga_offset:fpga_offset + fpga_size]
    fpga = fpga.ljust(len(fpga) + (-len(fpga) % PAGE_SIZE), b"\0")
    return fpga, data[mcu_offset:mcu_offset + mcu_size]


def send_report(write, report):
    if write(report) != REPORT_SIZE:
        raise FlashError("Short USB HID write.")


def flash_image(write, read, start_page, image):
    for page, offset in enumerate(range(0, len(image), PAGE_SIZE), start_page):
        try:
            payload = image[offset:offset + PAGE_SIZE]
            checksum = 0
            for index, value in enumerate(payload):
                word = checksum ^ index
                # Stock complements the xor result before doubling if bit 15
                # of the previous checksum was clear, then sets the low bit.
                step = 2 * word if checksum & 0x8000 else -2 * word - 1
                checksum = (step + value) & 0xFFFF
            payload += checksum.to_bytes(2, "little") + b"\0\0"
            page_id = page.to_bytes(2, "little")
            for fragment, start in enumerate(range(0, len(payload), FRAGMENT_SIZE)):
                report = b"F*" + page_id + bytes([fragment]) + payload[start:start + FRAGMENT_SIZE] + b"\0"
                send_report(write, report)
            ack = read()
            if len(ack) != REPORT_SIZE or ack[:4] != b"F+" + page_id:
                raise FlashError(f"Missing or incorrect ACK (received {ack[:4].hex() or 'nothing'}).")
        except (FlashError, OSError) as error:
            raise FlashError(f"Page 0x{page:04x}: {error}") from error


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("identify", help="identify one stagebox without sending update reports")
    for name, help_text in (("check", "validate a package against the connected stagebox without writing"),
                            ("flash", "program the matched FPGA and MCU, then restart")):
        commands.add_parser(name, help=help_text).add_argument("package", type=Path, metavar="ZIP_OR_EXE")
    args = parser.parse_args(argv)

    try:
        expected_model = None
        if args.command != "identify":
            package, data = read_package(args.package)
            expected_model, mcu_offset, mcu_size = package
        # Keep the verified handle through the write; never resolve the target twice.
        with open_target(args.command == "flash", expected_model) as (pid, write, read):
            model, variant, _, _ = TARGETS[pid]
            print(f"Detected {model} ({variant} FPGA, USB {VID:04x}:{pid:04x}).", flush=True)
            if args.command == "identify":
                return 0
            if args.command == "check":
                print("Stock v3.1 FPGA and MCU match. No data written.")
                return 0
            fpga, mcu = matched_images(pid, mcu_offset, mcu_size, data)
            try:
                print("Programming FPGA...", flush=True)
                flash_image(write, read, 0x1000, fpga)
                print("Programming MCU...", flush=True)
                flash_image(write, read, 4, mcu)
                send_report(write, RESTART)
            except (FlashError, OSError) as error:
                raise FlashError(f"{error} Update may be incomplete. Re-enter bootloader mode before retrying.") from error
            except KeyboardInterrupt:
                print("Update interrupted and may be incomplete. Re-enter bootloader mode before retrying.",
                      file=sys.stderr)
                return 130
            print("All pages acknowledged; restart requested. Verify normal boot on the stagebox.")
    except (FlashError, BadZipFile, OSError, ImportError, RuntimeError) as error:
        print(f"Error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
