"""Select a native USB backend; no third-party imports or executables."""

import sys

REPORT_SIZE = 63  # Unnumbered HID report, without Windows' leading zero.


def only_target(candidates):
    if not candidates:
        raise OSError("No supported USB stagebox found. Enter the stagebox's USB bootloader mode.")
    if len(candidates) != 1:
        raise OSError("Multiple matching USB interfaces/devices. Connect only one stagebox.")
    return candidates[0]


def open_device(vendor_id, product_ids):
    if sys.platform == "win32":
        from usb_windows import open_device as native_open
    elif sys.platform == "darwin":
        from usb_macos import open_device as native_open
    elif sys.platform == "linux":
        from usb_linux import open_device as native_open
    else:
        raise OSError(f"Unsupported operating system: {sys.platform}")
    return native_open(vendor_id, product_ids)
