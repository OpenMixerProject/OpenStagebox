"""Stagebox transport for the stock Windows HID driver."""

import ctypes as c
from contextlib import ExitStack, contextmanager
from ctypes import wintypes as w
from itertools import count

from stagebox_usb import REPORT_SIZE, only_target

_DWORD = c.c_uint32
_BOOL = c.c_int32
_BOOLEAN = c.c_ubyte  # HID's BOOLEAN is one byte, unlike Win32 BOOL.
_INVALID_HANDLE = c.c_void_p(-1).value
_ERROR_INSUFFICIENT_BUFFER = 122
_ERROR_NO_MORE_ITEMS = 259
_ERROR_IO_PENDING = 997
_WAIT_OBJECT_0 = 0
_WAIT_TIMEOUT = 258
_WINDOWS_REPORT_SIZE = REPORT_SIZE + 1
_HIDP_STATUS_SUCCESS = 0x00110000


class _GUID(c.Structure):
    _fields_ = [("Data1", _DWORD), ("Data2", w.WORD), ("Data3", w.WORD),
                ("Data4", c.c_ubyte * 8)]


class _InterfaceData(c.Structure):
    _fields_ = [("cbSize", _DWORD), ("InterfaceClassGuid", _GUID),
                ("Flags", _DWORD), ("Reserved", c.c_size_t)]


class _Attributes(c.Structure):
    _fields_ = [("Size", _DWORD), ("VendorID", w.USHORT),
                ("ProductID", w.USHORT), ("VersionNumber", w.USHORT)]


class _Caps(c.Structure):
    _fields_ = [("Usage", w.USHORT), ("UsagePage", w.USHORT),
                ("InputReportByteLength", w.USHORT), ("OutputReportByteLength", w.USHORT),
                ("FeatureReportByteLength", w.USHORT), ("Reserved", w.USHORT * 17),
                ("NumberLinkCollectionNodes", w.USHORT),
                ("NumberInputButtonCaps", w.USHORT), ("NumberInputValueCaps", w.USHORT),
                ("NumberInputDataIndices", w.USHORT),
                ("NumberOutputButtonCaps", w.USHORT), ("NumberOutputValueCaps", w.USHORT),
                ("NumberOutputDataIndices", w.USHORT),
                ("NumberFeatureButtonCaps", w.USHORT), ("NumberFeatureValueCaps", w.USHORT),
                ("NumberFeatureDataIndices", w.USHORT)]


class _Overlapped(c.Structure):
    # Use the Offset/OffsetHigh branch of OVERLAPPED's union, both zero for HID.
    _fields_ = [("Internal", c.c_size_t), ("InternalHigh", c.c_size_t),
                ("Offset", _DWORD), ("OffsetHigh", _DWORD), ("hEvent", w.HANDLE)]


def _bind(dll, name, result, *args):
    function = getattr(dll, name)
    function.restype = result
    function.argtypes = args


class _WindowsAPI:
    def __init__(self):
        self.hid = hid = c.WinDLL("hid", use_last_error=True)
        self.setup = setup = c.WinDLL("setupapi", use_last_error=True)
        self.kernel = kernel = c.WinDLL("kernel32", use_last_error=True)
        guid = c.POINTER(_GUID)
        interface = c.POINTER(_InterfaceData)
        dword = c.POINTER(_DWORD)
        overlapped = c.POINTER(_Overlapped)
        handle = w.HANDLE
        ptr = c.c_void_p

        _bind(hid, "HidD_GetHidGuid", None, guid)
        _bind(hid, "HidD_GetAttributes", _BOOLEAN, handle, c.POINTER(_Attributes))
        _bind(hid, "HidD_GetIndexedString", _BOOLEAN, handle, _DWORD, ptr, _DWORD)
        _bind(hid, "HidD_GetPreparsedData", _BOOLEAN, handle, c.POINTER(ptr))
        _bind(hid, "HidD_FreePreparsedData", _BOOLEAN, ptr)
        _bind(hid, "HidP_GetCaps", c.c_int32, ptr, c.POINTER(_Caps))
        _bind(hid, "HidP_InitializeReportForID", c.c_int32,
              c.c_int, c.c_ubyte, ptr, ptr, _DWORD)

        _bind(setup, "SetupDiGetClassDevsW", handle, guid, w.LPCWSTR, handle, _DWORD)
        _bind(setup, "SetupDiEnumDeviceInterfaces", _BOOL,
              handle, ptr, guid, _DWORD, interface)
        _bind(setup, "SetupDiGetDeviceInterfaceDetailW", _BOOL,
              handle, interface, ptr, _DWORD, dword, ptr)
        _bind(setup, "SetupDiDestroyDeviceInfoList", _BOOL, handle)

        _bind(kernel, "CreateFileW", handle,
              w.LPCWSTR, _DWORD, _DWORD, ptr, _DWORD, _DWORD, handle)
        _bind(kernel, "CreateEventW", handle, ptr, _BOOL, _BOOL, w.LPCWSTR)
        _bind(kernel, "CloseHandle", _BOOL, handle)
        for name in ("ReadFile", "WriteFile"):
            _bind(kernel, name, _BOOL, handle, ptr, _DWORD, dword, overlapped)
        _bind(kernel, "WaitForSingleObject", _DWORD, handle, _DWORD)
        _bind(kernel, "GetOverlappedResult", _BOOL, handle, overlapped, dword, _BOOL)
        _bind(kernel, "CancelIoEx", _BOOL, handle, overlapped)


def _winerror(action, code=None):
    if code is None:
        code = c.get_last_error()
    return c.WinError(code, f"{action}: {c.FormatError(code).strip()}")


def _device_paths(api):
    guid = _GUID()
    api.hid.HidD_GetHidGuid(c.byref(guid))
    setup = api.setup
    flags = 0x02 | 0x10  # DIGCF_PRESENT | DIGCF_DEVICEINTERFACE
    devices = setup.SetupDiGetClassDevsW(c.byref(guid), None, None, flags)
    if devices == _INVALID_HANDLE:
        raise _winerror("Enumerating HID devices")
    try:
        paths = []
        for index in count():
            interface = _InterfaceData(cbSize=c.sizeof(_InterfaceData))
            if not setup.SetupDiEnumDeviceInterfaces(
                    devices, None, c.byref(guid), index, c.byref(interface)):
                code = c.get_last_error()
                if code == _ERROR_NO_MORE_ITEMS:
                    return paths
                raise _winerror("Enumerating HID interfaces", code)
            required = _DWORD()
            # SetupAPI packs this structure to 1 byte on x86. DevicePath is
            # at offset 4 on both ABIs, even though cbSize differs.
            detail_size = 8 if c.sizeof(c.c_void_p) == 8 else 6
            if setup.SetupDiGetDeviceInterfaceDetailW(
                    devices, c.byref(interface), None, 0, c.byref(required), None):
                raise OSError("SetupAPI did not return a HID interface path size.")
            code = c.get_last_error()
            if code != _ERROR_INSUFFICIENT_BUFFER or required.value < detail_size:
                raise _winerror("Sizing HID interface path", code)
            detail = c.create_string_buffer(required.value)
            _DWORD.from_buffer(detail).value = detail_size
            if not setup.SetupDiGetDeviceInterfaceDetailW(
                    devices, c.byref(interface), detail, required.value, None, None):
                raise _winerror("Reading HID interface path")
            paths.append(c.wstring_at(c.addressof(detail) + c.sizeof(_DWORD)))
    finally:
        setup.SetupDiDestroyDeviceInfoList(devices)


class _Device:
    def __init__(self, api, handle, pid, access_error):
        self._api = api
        self._handle = handle
        self.pid = pid
        self._access_error = access_error
        self._prepared = False

    def bootloader_marker(self) -> str:
        # USB strings can contain at most 126 UTF-16 code units plus a NUL.
        buffer = c.create_unicode_buffer(127)
        if not self._api.hid.HidD_GetIndexedString(self._handle, 4, buffer, c.sizeof(buffer)):
            raise _winerror("Reading USB indexed string #4")
        return buffer.value

    def prepare(self):
        if self._access_error is not None:
            raise _winerror("Opening the stagebox for read/write", self._access_error)
        hid = self._api.hid
        data = c.c_void_p()
        if not hid.HidD_GetPreparsedData(self._handle, c.byref(data)):
            raise _winerror("Reading HID preparsed data")
        try:
            caps = _Caps()
            status = hid.HidP_GetCaps(data, c.byref(caps))
            if status != _HIDP_STATUS_SUCCESS:
                raise OSError(f"HidP_GetCaps failed (status 0x{status & 0xffffffff:08x}).")
            if (caps.InputReportByteLength != _WINDOWS_REPORT_SIZE
                    or caps.OutputReportByteLength != _WINDOWS_REPORT_SIZE):
                raise OSError(f"Expected {_WINDOWS_REPORT_SIZE}-byte Windows HID input and output reports.")
            # This parses the descriptor locally; it doesn't send a report.
            buffer = c.create_string_buffer(_WINDOWS_REPORT_SIZE)
            for report_type in (0, 1):  # HidP_Input, HidP_Output
                status = hid.HidP_InitializeReportForID(report_type, 0, data, buffer,
                                                        _WINDOWS_REPORT_SIZE)
                if status != _HIDP_STATUS_SUCCESS:
                    raise OSError("Expected unnumbered HID input and output reports.")
        finally:
            hid.HidD_FreePreparsedData(data)
        self._prepared = True

    def _transfer(self, operation, buffer, timeout_ms):
        if not self._prepared:
            raise OSError("Windows HID transfers require prepare() first.")
        kernel = self._api.kernel
        overlapped = _Overlapped()
        request = c.byref(overlapped)
        transferred = _DWORD()
        event = kernel.CreateEventW(None, True, False, None)
        if not event:
            raise _winerror("Creating HID transfer event")
        overlapped.hEvent = event
        complete = False
        try:
            if not getattr(kernel, operation)(self._handle, buffer, len(buffer), None, request):
                code = c.get_last_error()
                if code != _ERROR_IO_PENDING:
                    complete = True  # The request failed without queuing I/O.
                    raise _winerror(operation, code)
                result = kernel.WaitForSingleObject(event, timeout_ms)
                if result == _WAIT_TIMEOUT:
                    raise TimeoutError(f"HID {operation} timed out after {timeout_ms} ms.")
                if result != _WAIT_OBJECT_0:
                    raise _winerror(f"Waiting for HID {operation}")
            complete = True
            if not kernel.GetOverlappedResult(self._handle, request, c.byref(transferred), False):
                raise _winerror(f"Completing HID {operation}")
            return transferred.value
        finally:
            try:
                if not complete:
                    # Cancellation is asynchronous, and completion can race it.
                    # Keep both the OVERLAPPED and report buffer alive until the
                    # driver completes the request, even after another Ctrl-C.
                    while True:
                        try:
                            kernel.CancelIoEx(self._handle, request)
                            kernel.GetOverlappedResult(self._handle, request,
                                                       c.byref(transferred), True)
                            break
                        except KeyboardInterrupt:
                            continue
            finally:
                kernel.CloseHandle(event)

    def write(self, report) -> int:
        if len(report) != REPORT_SIZE:
            raise OSError(f"Expected a {REPORT_SIZE}-byte HID report.")
        buffer = c.create_string_buffer(b"\0" + report, _WINDOWS_REPORT_SIZE)
        return max(0, self._transfer("WriteFile", buffer, 200) - 1)

    def read(self) -> bytes:
        buffer = c.create_string_buffer(_WINDOWS_REPORT_SIZE)
        if self._transfer("ReadFile", buffer, 2000) != len(buffer):
            raise OSError("Short Windows HID read.")
        if buffer[0] != b"\0":
            raise OSError("Unexpected nonzero Windows HID report ID.")
        return buffer.raw[1:]


@contextmanager
def open_device(vendor_id, product_ids):
    """Select one HID collection by attributes read from its open handle."""
    api = _WindowsAPI()
    kernel = api.kernel
    product_ids = set(product_ids)
    usb_ids = tuple(f"vid_{vendor_id:04x}&pid_{pid:04x}" for pid in product_ids)
    candidates = []
    with ExitStack() as handles:
        for path in _device_paths(api):
            # The path may indicate an unreadable candidate, but only real
            # attributes on an open handle can authorize a device.
            candidate_path = any(usb_id in path.lower() for usb_id in usb_ids)
            share = 0x01 | 0x02  # FILE_SHARE_READ | FILE_SHARE_WRITE
            flags = 0x40000000  # FILE_FLAG_OVERLAPPED
            access = 0x80000000 | 0x40000000  # GENERIC_READ | GENERIC_WRITE
            handle = kernel.CreateFileW(path, access, share, None, 3, flags, None)  # OPEN_EXISTING
            access_error = None
            if handle == _INVALID_HANDLE:
                access_error = c.get_last_error()
                # A metadata-only handle can still identify a device and count
                # toward ambiguity. Never reopen it to upgrade access in prepare().
                handle = kernel.CreateFileW(path, 0, share, None, 3, flags, None)
                if handle == _INVALID_HANDLE:
                    if candidate_path:
                        raise _winerror("Opening a possible stagebox")
                    continue
            keep = False
            try:
                attributes = _Attributes(Size=c.sizeof(_Attributes))
                if not api.hid.HidD_GetAttributes(handle, c.byref(attributes)):
                    if candidate_path:
                        raise _winerror("Reading a possible stagebox's USB identity")
                elif attributes.VendorID == vendor_id and attributes.ProductID in product_ids:
                    candidates.append(_Device(api, handle, attributes.ProductID, access_error))
                    handles.callback(kernel.CloseHandle, handle)
                    keep = True
            finally:
                if not keep:
                    kernel.CloseHandle(handle)
        yield only_target(candidates)
