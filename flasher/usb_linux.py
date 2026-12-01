"""Stagebox HID reports over Linux usbfs, without libusb."""

import ctypes
import errno
import fcntl
import os
import sys
from contextlib import contextmanager
from pathlib import Path

from stagebox_usb import REPORT_SIZE, only_target

_SYSFS = Path("/sys/bus/usb/devices")
_USBFS = Path("/dev/bus/usb")


# Linux UAPI: include/uapi/linux/usbdevice_fs.h. Pointer fields must have
# native alignment and size, including when using 32-bit Python.
class _Control(ctypes.Structure):
    _fields_ = [("request_type", ctypes.c_uint8), ("request", ctypes.c_uint8),
                ("value", ctypes.c_uint16), ("index", ctypes.c_uint16),
                ("length", ctypes.c_uint16), ("timeout", ctypes.c_uint32),
                ("data", ctypes.c_void_p)]


class _Bulk(ctypes.Structure):
    _fields_ = [("endpoint", ctypes.c_uint), ("length", ctypes.c_uint),
                ("timeout", ctypes.c_uint), ("data", ctypes.c_void_p)]


class _DisconnectClaim(ctypes.Structure):
    _fields_ = [("interface", ctypes.c_uint), ("flags", ctypes.c_uint),
                ("driver", ctypes.c_char * 256)]


class _DriverIoctl(ctypes.Structure):
    _fields_ = [("interface", ctypes.c_int), ("code", ctypes.c_int),
                ("data", ctypes.c_void_p)]


# asm-generic/ioctl.h and the architectures with 3-bit direction fields.
_LEGACY_IOC = os.uname().machine.lower().startswith(("alpha", "mips", "ppc", "powerpc", "sparc"))
_IOC_NONE = 1 << 29 if _LEGACY_IOC else 0
_IOC_READ = 2 << (29 if _LEGACY_IOC else 30)
_IOC_WRITE = (4 << 29) if _LEGACY_IOC else (1 << 30)


def _usb_ioctl(number, direction, argument=None):
    size = ctypes.sizeof(argument) if argument is not None else 0
    return direction | (size << 16) | (ord("U") << 8) | number


_CONTROL = _usb_ioctl(0, _IOC_READ | _IOC_WRITE, _Control)
_BULK = _usb_ioctl(2, _IOC_READ | _IOC_WRITE, _Bulk)
_CLAIM_INTERFACE = _usb_ioctl(15, _IOC_READ, ctypes.c_uint)
_RELEASE_INTERFACE = _usb_ioctl(16, _IOC_READ, ctypes.c_uint)
_DRIVER_IOCTL = _usb_ioctl(18, _IOC_READ | _IOC_WRITE, _DriverIoctl)
_CONNECT = _usb_ioctl(23, _IOC_NONE)
_DISCONNECT_CLAIM = _usb_ioctl(27, _IOC_READ, _DisconnectClaim)
_DISCONNECT_CLAIM_IF_DRIVER = 1


def _ioctl(fd, request, argument):
    # A writable buffer makes fcntl.ioctl return the native integer result
    # (the transferred byte count for CONTROL and BULK), not the struct bytes.
    return fcntl.ioctl(fd, request, bytearray(argument))


def _candidates(vendor_id, product_ids):
    matches = []
    for entry in _SYSFS.iterdir():
        try:
            if int((entry / "idVendor").read_bytes(), 16) != vendor_id:
                continue
            pid = int((entry / "idProduct").read_bytes(), 16)
            if pid not in product_ids:
                continue
            bus = int((entry / "busnum").read_bytes())
            address = int((entry / "devnum").read_bytes())
            if bus < 1 or not 1 <= address <= 127:
                raise ValueError("invalid USB bus or device address")
        except (FileNotFoundError, NotADirectoryError):
            # Interface entries and devices that vanished during enumeration.
            continue
        except ValueError as error:
            raise OSError(f"Invalid USB sysfs attributes for {entry}.") from error
        matches.append((_USBFS / f"{bus:03d}" / f"{address:03d}", pid))
    return matches


def _hid_interface(config):
    hid_interfaces = []
    interface = None
    endpoints = []
    owners = {}
    alternates = set()
    offset = 0
    while offset < len(config):
        length = config[offset]
        desc = config[offset:offset + length]
        if length < 2 or len(desc) != length:
            raise OSError("Malformed USB configuration descriptor.")
        offset += length
        if desc[1] == 4:  # INTERFACE
            if length < 9:
                raise OSError("Malformed USB interface descriptor.")
            interface, alternate = desc[2:4]
            if (interface, alternate) in alternates:
                raise OSError("Duplicate USB interface descriptor.")
            alternates.add((interface, alternate))
            endpoints = []
            if desc[5] == 3 and alternate == 0:  # HID, default alternate
                hid_interfaces.append((interface, endpoints))
        elif desc[1] == 5:  # ENDPOINT
            if length < 7 or interface is None:
                raise OSError("Malformed USB endpoint descriptor.")
            addr = desc[2]
            if not addr & 0x0f or addr & 0x70:
                raise OSError("Invalid USB endpoint address.")
            owners.setdefault(addr, set()).add(interface)
            packet_size = int.from_bytes(desc[4:6], "little") & 0x7ff
            if desc[3] & 3 == 3 and packet_size >= REPORT_SIZE:  # interrupt
                endpoints.append(addr)

    if len(hid_interfaces) != 1:
        raise OSError("Expected exactly one USB HID interface.")
    interface, endpoints = hid_interfaces[0]
    incoming = [addr for addr in endpoints if addr & 0x80]
    outgoing = [addr for addr in endpoints if not addr & 0x80]
    if len(incoming) != 1 or len(outgoing) != 1:
        raise OSError("Expected one 63-byte-capable HID interrupt endpoint in each direction.")
    # usbfs finds the interface by endpoint address across all alternates.
    if any(owners[addr] != {interface} for addr in (incoming[0], outgoing[0])):
        raise OSError("HID endpoint address is shared with another USB interface.")
    return interface, incoming[0], outgoing[0], any(
        number == interface and alt != 0 for number, alt in alternates
    )


class _Device:
    def __init__(self, fd, vendor_id, expected_pid):
        self._fd = fd
        self._interface = None
        self._reattach = False
        self._endpoints = None
        # usbfs read() starts with this opened device's cached descriptor;
        # devio.c converts the device descriptor's u16 fields to host order.
        desc = os.read(fd, 18)
        if len(desc) != 18 or desc[:2] != b"\x12\x01":
            raise OSError("Invalid USB device descriptor.")
        vid = int.from_bytes(desc[8:10], sys.byteorder)
        self.pid = int.from_bytes(desc[10:12], sys.byteorder)
        if (vid, self.pid) != (vendor_id, expected_pid):
            raise OSError("USB device changed during enumeration; no data written.")
        self._config_count = desc[17]

    def _control_in(self, request_type, request, value, index, length):
        data = ctypes.create_string_buffer(length)
        transfer = _Control(request_type, request, value, index, length, 1000, ctypes.addressof(data))
        count = _ioctl(self._fd, _CONTROL, transfer)
        return data.raw[:count]

    def _string(self, index, language):
        desc = self._control_in(0x80, 6, 0x0300 | index, language, 255)
        if len(desc) < 2 or len(desc) % 2 or desc[:2] != bytes((len(desc), 3)):
            raise OSError(f"Invalid USB string descriptor #{index}.")
        return desc[2:]

    def bootloader_marker(self):
        languages = self._string(0, 0)
        language = int.from_bytes(languages[:2], "little")
        if not language:
            raise OSError("USB device did not advertise a string language ID.")
        try:
            return self._string(4, language).decode("utf-16-le")
        except UnicodeDecodeError as error:
            raise OSError("USB string descriptor #4 is not valid UTF-16LE.") from error

    def _configuration(self, active):
        # Configuration descriptors follow the device descriptor in usbfs.
        # Their bytes (unlike the VID/PID above) are in USB wire order.
        os.lseek(self._fd, 18, os.SEEK_SET)
        for _ in range(self._config_count):
            header = os.read(self._fd, 9)
            if len(header) != 9 or header[:2] != b"\x09\x02":
                raise OSError("Invalid USB configuration descriptor.")
            length = int.from_bytes(header[2:4], "little") - len(header)
            if length < 0:
                raise OSError("Invalid USB configuration descriptor length.")
            tail = os.read(self._fd, length)
            if len(tail) != length:
                raise OSError("Truncated USB configuration descriptor.")
            if header[5:6] == active:
                return header + tail
        raise OSError("Active USB configuration descriptor not found.")

    def prepare(self):
        if self._interface is not None:
            raise OSError("USB interface has already been claimed.")
        active = self._control_in(0x80, 8, 0, 0, 1)  # GET_CONFIGURATION
        if not active or active == b"\0":
            raise OSError("USB device is not configured.")
        number, incoming, outgoing, has_alternates = _hid_interface(self._configuration(active))

        # Arm cleanup before claiming, including for KeyboardInterrupt after
        # the kernel has completed an ioctl. RELEASE only releases our claim.
        self._interface = number
        try:
            _ioctl(self._fd, _CLAIM_INTERFACE, ctypes.c_uint(number))
        except OSError as error:
            self._interface = None
            if error.errno != errno.EBUSY:
                raise
            self._interface = number
            self._reattach = True
            try:
                # Atomically detach and claim only if owned by the USB HID
                # driver (not another userspace claim or an unrelated driver).
                _ioctl(self._fd, _DISCONNECT_CLAIM,
                       _DisconnectClaim(number, _DISCONNECT_CLAIM_IF_DRIVER, b"usbhid"))
            except OSError as error:
                if error.errno in (errno.EBUSY, errno.ENOTTY, errno.EACCES):
                    self._interface = None
                    self._reattach = False
                # Other errors can occur after detaching, before the claim
                # succeeds. Keep cleanup armed in that case.
                raise

        if self._control_in(0x80, 8, 0, 0, 1) != active:
            raise OSError("Active USB configuration changed while claiming the interface.")
        if has_alternates and self._control_in(0x81, 10, 0, number, 1) != b"\0":  # GET_INTERFACE
            raise OSError("USB HID interface is not using its default alternate setting.")
        self._endpoints = (incoming, outgoing)

    def write(self, report):
        if self._endpoints is None or not isinstance(report, bytes) or len(report) != REPORT_SIZE:
            raise OSError("USB HID write requires a prepared interface and one 63-byte report.")
        data = ctypes.create_string_buffer(report, REPORT_SIZE)
        return self._transfer(self._endpoints[1], data, 200)

    def read(self):
        if self._endpoints is None:
            raise OSError("USB HID interface has not been prepared.")
        data = ctypes.create_string_buffer(REPORT_SIZE)
        count = self._transfer(self._endpoints[0], data, 2000)
        return data.raw[:count]

    def _transfer(self, endpoint, data, timeout):
        # Linux drivers/usb/core/devio.c: do_proc_bulk() also handles
        # interrupt endpoints, using the endpoint's polling interval.
        transfer = _Bulk(endpoint, REPORT_SIZE, timeout, ctypes.addressof(data))
        return _ioctl(self._fd, _BULK, transfer)

    def _release(self):
        self._endpoints = None
        if self._interface is None:
            return
        try:
            try:
                _ioctl(self._fd, _RELEASE_INTERFACE, ctypes.c_uint(self._interface))
            except OSError as error:
                # If detach succeeded but claim did not, there is no claim
                # to release, but the kernel driver still needs reattaching.
                if not self._reattach or error.errno != errno.EINVAL:
                    raise
            if self._reattach:
                _ioctl(self._fd, _DRIVER_IOCTL, _DriverIoctl(self._interface, _CONNECT, None))
        except OSError as error:
            # Normal after a successful restart. Don't hide an update error
            # or convert a successful restart into a failed flash.
            if error.errno not in (errno.ENODEV, errno.ESHUTDOWN):
                print(f"USB cleanup: {error}", file=sys.stderr)
        finally:
            self._interface = None
            self._reattach = False


@contextmanager
def open_device(vendor_id, product_ids):
    path, pid = only_target(_candidates(vendor_id, frozenset(product_ids)))
    fd = os.open(path, os.O_RDWR)
    try:
        device = _Device(fd, vendor_id, pid)
        try:
            yield device
        finally:
            try:
                device._release()
            finally:
                device._fd = -1
    finally:
        os.close(fd)
