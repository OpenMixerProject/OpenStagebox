"""IOKit USB calls for the stagebox HID bootloader on macOS."""

import ctypes as C
from collections import deque
from contextlib import ExitStack, contextmanager
from time import monotonic

from stagebox_usb import REPORT_SIZE, only_target

U8, U16, U32, I32, PTR = C.c_uint8, C.c_uint16, C.c_uint32, C.c_int32, C.c_void_p
P = C.POINTER
NOT_OPEN = 0xE00002CD
HID_CALLBACK = C.CFUNCTYPE(None, PTR, I32, PTR, I32, U32, PTR, C.c_long)


class _UUID(C.Structure):
    _fields_ = [("bytes", U8 * 16)]


class _ControlRequest(C.Structure):
    # IOUSBDevRequestTO in <IOKit/usb/USB.h>.
    _fields_ = [("request_type", U8), ("request", U8), ("value", U16),
                ("index", U16), ("length", U16), ("data", PTR), ("transferred", U32),
                ("no_data_timeout", U32), ("completion_timeout", U32)]


def _checked(status, action):
    if status:
        raise OSError(f"{action} failed (IOKit 0x{status & 0xFFFFFFFF:08x}).")


def _method(handle, slot, result, *types):
    # QueryInterface returns a pointer to an interface table pointer. The
    # slots below refer to the exact version-300 UUIDs in <IOKit/usb/IOUSBLib.h>.
    address = C.cast(handle, P(P(PTR))).contents[slot]
    function = C.CFUNCTYPE(result, PTR, *types)(address)
    return lambda *args: function(handle, *args)


def _bind(library, name, result, *types):
    function = getattr(library, name)
    function.restype, function.argtypes = result, types
    return function


class _Native:
    def __init__(self):
        io = C.CDLL("/System/Library/Frameworks/IOKit.framework/IOKit")
        cf = C.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
        self.service_matching = _bind(io, "IOServiceMatching", PTR, C.c_char_p)
        self.matching_services = _bind(io, "IOServiceGetMatchingServices", I32, U32, PTR, P(U32))
        self.iterator_next = _bind(io, "IOIteratorNext", U32, U32)
        self.release = _bind(io, "IOObjectRelease", I32, U32)
        self.registry_property = _bind(io, "IORegistryEntryCreateCFProperty", PTR, U32, PTR, PTR, U32)
        self.registry_id = _bind(io, "IORegistryEntryGetRegistryEntryID", I32, U32, P(C.c_uint64))
        self.parent_entry = _bind(io, "IORegistryEntryGetParentEntry", I32, U32, C.c_char_p, P(U32))
        self.create_plugin = _bind(io, "IOCreatePlugInInterfaceForService", I32, U32, PTR, PTR, P(PTR), P(I32))
        self.destroy_plugin = _bind(io, "IODestroyPlugInInterface", I32, PTR)
        self.hid_create = _bind(io, "IOHIDDeviceCreate", PTR, PTR, U32)
        self.hid_open = _bind(io, "IOHIDDeviceOpen", I32, PTR, U32)
        self.hid_close = _bind(io, "IOHIDDeviceClose", I32, PTR, U32)
        self.hid_register = _bind(io, "IOHIDDeviceRegisterInputReportCallback", None,
                                  PTR, PTR, C.c_long, HID_CALLBACK, PTR)
        self.hid_write = _bind(io, "IOHIDDeviceSetReportWithCallback", I32,
                               PTR, I32, C.c_long, PTR, C.c_long, C.c_double, HID_CALLBACK, PTR)
        self.hid_schedule = _bind(io, "IOHIDDeviceScheduleWithRunLoop", None, PTR, PTR, PTR)
        self.hid_unschedule = _bind(io, "IOHIDDeviceUnscheduleFromRunLoop", None, PTR, PTR, PTR)
        self.constant_uuid = _bind(cf, "CFUUIDGetConstantUUIDWithBytes", PTR, PTR, *([U8] * 16))
        self.cf_string = _bind(cf, "CFStringCreateWithCString", PTR, PTR, C.c_char_p, U32)
        self.number_value = _bind(cf, "CFNumberGetValue", C.c_bool, PTR, C.c_long, PTR)
        self.type_id = _bind(cf, "CFGetTypeID", C.c_ulong, PTR)
        self.number_type = _bind(cf, "CFNumberGetTypeID", C.c_ulong)()
        self.cf_release = _bind(cf, "CFRelease", None, PTR)
        self.current_loop = _bind(cf, "CFRunLoopGetCurrent", PTR)
        self.run_loop = _bind(cf, "CFRunLoopRunInMode", I32, PTR, C.c_double, C.c_bool)
        self.default_mode = PTR.in_dll(cf, "kCFRunLoopDefaultMode")

    def number(self, entry, key):
        key = self.cf_string(None, key, 0x0600)  # ASCII
        if not key:
            raise OSError("Cannot allocate IOKit property key.")
        try:
            value = self.registry_property(entry, key, None, 0)
        finally:
            self.cf_release(key)
        if value:
            try:
                number = I32()
                if self.type_id(value) == self.number_type and self.number_value(value, 3, C.byref(number)):
                    return number.value  # kCFNumberSInt32Type
            finally:
                self.cf_release(value)
        return None

    @contextmanager
    def entries(self, service_class):
        matching = self.service_matching(service_class)
        if not matching:
            raise OSError("Could not create the IOKit USB matcher.")
        iterator = U32()
        _checked(self.matching_services(0, matching, C.byref(iterator)), "Enumerating USB devices")
        objects = []
        try:
            while entry := self.iterator_next(iterator.value):
                objects.append(entry)
            yield objects
        finally:
            for entry in objects:
                self.release(entry)
            self.release(iterator.value)

    def belongs_to(self, entry, usb_id):
        # Bind the HID collection to the USB device that supplied string #4.
        # A matching VID/PID or serial number alone would not identify it.
        parent = U32()
        previous = entry
        try:
            while not self.parent_entry(previous, b"IOService", C.byref(parent)):
                if previous != entry:
                    self.release(previous)
                previous = parent.value
                registry_id = C.c_uint64()
                _checked(self.registry_id(previous, C.byref(registry_id)), "Reading USB parent identity")
                if registry_id.value == usb_id:
                    return True
        finally:
            if previous != entry:
                self.release(previous)
        return False

    @contextmanager
    def device_interface(self, service):
        plugin = PTR()
        handle = PTR()
        # kIOUSBDeviceUserClientTypeID
        plugin_type = self.constant_uuid(None, *bytes.fromhex("9dc7b7809ec011d4a54f000a27052861"))
        # kIOCFPlugInInterfaceID
        plugin_interface = self.constant_uuid(None, *bytes.fromhex("c244e858109c11d491d40050e4c6426f"))
        _checked(self.create_plugin(service, plugin_type, plugin_interface, C.byref(plugin), C.byref(I32())),
                 "Creating USB plug-in")
        try:
            # kIOUSBDeviceInterfaceID300
            uuid = _UUID((U8 * 16).from_buffer_copy(bytes.fromhex("396104f7943d489390f169bd6cf5c2eb")))
            _checked(_method(plugin, 1, I32, _UUID, P(PTR))(uuid, C.byref(handle)),  # QueryInterface
                     "Opening USB plug-in interface")
        finally:
            self.destroy_plugin(plugin)
        try:
            yield handle
        finally:
            _method(handle, 3, U32)()  # Release


class _Device:
    def __init__(self, native, handle, usb_entry, vendor_id, product_ids, stack):
        self._native = native
        self._device = handle
        self._usb_entry = usb_entry
        self._stack = stack
        self._pending = None
        vendor, product = U16(), U16()
        _checked(_method(handle, 13, I32, P(U16))(C.byref(vendor)), "GetDeviceVendor")
        _checked(_method(handle, 14, I32, P(U16))(C.byref(product)), "GetDeviceProduct")
        if vendor.value != vendor_id or product.value not in product_ids:
            raise OSError("USB identity changed while opening the stagebox.")
        self.pid = product.value

    def _string_descriptor(self, index, language):
        buf = C.create_string_buffer(255)
        req = _ControlRequest(0x80, 6, 0x0300 | index, language, len(buf), C.addressof(buf), 0, 1000, 1000)
        request = _method(self._device, 30, I32, P(_ControlRequest))  # DeviceRequestTO
        status = request(C.byref(req))
        # Read-only control requests normally do not require opening the whole
        # device. Open briefly if this device's user client requires it.
        if status & 0xFFFFFFFF == NOT_OPEN:
            _checked(_method(self._device, 8, I32)(), "USBDeviceOpen")
            try:
                status = request(C.byref(req))
            finally:
                _method(self._device, 9, I32)()  # USBDeviceClose
        _checked(status, f"Reading USB string #{index}")
        data = buf.raw[:req.transferred]
        if len(data) < 4 or data[1] != 3 or not 4 <= data[0] <= len(data) or data[0] % 2:
            raise OSError(f"Invalid USB string descriptor #{index}.")
        return data[2:data[0]]

    def bootloader_marker(self):
        languages = self._string_descriptor(0, 0)
        language = int.from_bytes(languages[:2], "little")
        if not language:
            raise OSError("USB device did not advertise a string language ID.")
        try:
            return self._string_descriptor(4, language).decode("utf-16-le")
        except UnicodeDecodeError as error:
            raise OSError("USB string descriptor #4 is not valid UTF-16LE.") from error

    def prepare(self):
        native, stack = self._native, self._stack
        usb_id = C.c_uint64()
        _checked(native.registry_id(self._usb_entry, C.byref(usb_id)), "Reading USB device identity")
        with native.entries(b"IOHIDDevice") as entries:
            devices = [entry for entry in entries if native.belongs_to(entry, usb_id.value)]
            if len(devices) != 1:
                raise OSError("Expected exactly one macOS HID device belonging to the verified USB stagebox.")
            entry = devices[0]
            if any(native.number(entry, key) != REPORT_SIZE
                   for key in (b"MaxInputReportSize", b"MaxOutputReportSize")):
                raise OSError("Expected 63-byte macOS HID input and output reports.")
            hid = native.hid_create(None, entry)
            if not hid:
                raise OSError("Could not create the stagebox HID handle.")
        stack.callback(native.cf_release, hid)
        _checked(native.hid_open(hid, 1), "Opening the stagebox HID device exclusively")
        stack.callback(native.hid_close, hid, 1)  # kIOHIDOptionsTypeSeizeDevice
        self._hid = hid

        self._reports = deque()

        @HID_CALLBACK
        def arrived(_context, status, _sender, kind, report_id, data, length):
            report = (C.string_at(data, length)
                      if not status and kind == 0 and report_id == 0 and length == REPORT_SIZE else b"")
            self._reports.append((status, report))

        self._input = (C.create_string_buffer(REPORT_SIZE), arrived)
        native.hid_register(hid, self._input[0], REPORT_SIZE, arrived, None)
        loop = native.current_loop()
        native.hid_schedule(hid, loop, native.default_mode)
        stack.callback(native.hid_unschedule, hid, loop, native.default_mode)

    def _wait(self, results, timeout):
        deadline = monotonic() + timeout
        while not results and (remaining := deadline - monotonic()) > 0:
            self._native.run_loop(self._native.default_mode, remaining, True)
        if not results:
            raise TimeoutError("USB HID transfer timed out.")

    def write(self, report):
        if len(report) != REPORT_SIZE:
            raise OSError("Invalid USB HID report length.")
        result = []

        @HID_CALLBACK
        def finished(_context, status, _sender, _kind, _report_id, _data, _length):
            result.append(status)

        # The OS owns transfer completion. On a timeout leave these objects
        # live until unschedule/close releases the HID handle.
        buf = C.create_string_buffer(report, len(report))
        self._pending = (buf, finished)
        _checked(self._native.hid_write(self._hid, 1, 0, buf, len(buf), 1000.0, finished, None),
                 "Submitting HID output report")
        self._wait(result, 1.25)
        self._pending = None
        _checked(result[0], "Writing USB HID report")
        return len(report)

    def read(self):
        self._wait(self._reports, 2)
        status, report = self._reports.popleft()
        _checked(status, "Reading USB HID report")
        return report


@contextmanager
def open_device(vendor_id, product_ids):
    native = _Native()
    with ExitStack() as stack:
        entries = stack.enter_context(native.entries(b"IOUSBHostDevice"))
        entry = only_target([e for e in entries if native.number(e, b"idVendor") == vendor_id
                             and native.number(e, b"idProduct") in product_ids])
        handle = stack.enter_context(native.device_interface(entry))
        device = _Device(native, handle, entry, vendor_id, product_ids, stack)
        yield device
