"""IOKit USB calls for the stagebox HID bootloader on macOS."""

import ctypes as C
from contextlib import ExitStack, contextmanager
from time import monotonic

from stagebox_usb import REPORT_SIZE, only_target

U8, U16, U32, I32, PTR = C.c_uint8, C.c_uint16, C.c_uint32, C.c_int32, C.c_void_p
P = C.POINTER
NOT_OPEN = 0xE00002CD
CALLBACK = C.CFUNCTYPE(None, PTR, I32, PTR)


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
        self.create_plugin = _bind(io, "IOCreatePlugInInterfaceForService", I32, U32, PTR, PTR, P(PTR), P(I32))
        self.destroy_plugin = _bind(io, "IODestroyPlugInInterface", I32, PTR)
        self.constant_uuid = _bind(cf, "CFUUIDGetConstantUUIDWithBytes", PTR, PTR, *([U8] * 16))
        self.cf_string = _bind(cf, "CFStringCreateWithCString", PTR, PTR, C.c_char_p, U32)
        self.number_value = _bind(cf, "CFNumberGetValue", C.c_bool, PTR, C.c_long, PTR)
        self.type_id = _bind(cf, "CFGetTypeID", C.c_ulong, PTR)
        self.number_type = _bind(cf, "CFNumberGetTypeID", C.c_ulong)()
        self.cf_release = _bind(cf, "CFRelease", None, PTR)
        self.current_loop = _bind(cf, "CFRunLoopGetCurrent", PTR)
        self.add_source = _bind(cf, "CFRunLoopAddSource", None, PTR, PTR, PTR)
        self.remove_source = _bind(cf, "CFRunLoopRemoveSource", None, PTR, PTR, PTR)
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
    def entries(self, iterator):
        objects = []
        try:
            while entry := self.iterator_next(iterator):
                objects.append(entry)
            yield objects
        finally:
            for entry in objects:
                self.release(entry)
            self.release(iterator)

    @contextmanager
    def interface(self, service, plugin_id, interface_id):
        plugin = PTR()
        handle = PTR()
        plugin_type = self.constant_uuid(None, *bytes.fromhex(plugin_id))
        # kIOCFPlugInInterfaceID
        plugin_interface = self.constant_uuid(None, *bytes.fromhex("c244e858109c11d491d40050e4c6426f"))
        _checked(self.create_plugin(service, plugin_type, plugin_interface, C.byref(plugin), C.byref(I32())),
                 "Creating USB plug-in")
        try:
            uuid = _UUID((U8 * 16).from_buffer_copy(bytes.fromhex(interface_id)))
            _checked(_method(plugin, 1, I32, _UUID, P(PTR))(uuid, C.byref(handle)),  # QueryInterface
                     "Opening USB plug-in interface")
        finally:
            self.destroy_plugin(plugin)
        try:
            yield handle
        finally:
            _method(handle, 3, U32)()  # Release


class _Device:
    def __init__(self, native, handle, vendor_id, product_ids, stack):
        self._native = native
        self._device = handle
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
        return self._string_descriptor(4, language).decode("utf-16-le", errors="replace")

    def prepare(self):
        native, stack = self._native, self._stack
        request = (U16 * 4)(3, 0xFFFF, 0xFFFF, 0)  # HID class, any subclass/protocol, alt 0
        iterator = U32()
        _checked(_method(self._device, 28, I32, P(U16), P(U32))(request, C.byref(iterator)),
                 "CreateInterfaceIterator")
        entries = stack.enter_context(native.entries(iterator.value))
        if len(entries) != 1:
            raise OSError("Expected exactly one USB HID interface.")
        interface = stack.enter_context(native.interface(
            entries[0], "2d9786c69ef311d4ad51000a27052861", "bceaaddc884d4f27834036d69fab90f6"))
        _checked(_method(interface, 44, I32)(), "USBInterfaceOpenSeize")
        stack.callback(_method(interface, 9, I32))  # USBInterfaceClose

        count = U8()
        _checked(_method(interface, 19, I32, P(U8))(C.byref(count)), "GetNumEndpoints")
        pipe_properties = _method(interface, 26, I32, U8, P(U8), P(U8), P(U8), P(U16), P(U8))
        pipes = {0: [], 1: []}  # USB OUT and IN
        for pipe in range(1, count.value + 1):
            direction, number, kind, packet, interval = U8(), U8(), U8(), U16(), U8()
            _checked(pipe_properties(pipe, C.byref(direction), C.byref(number), C.byref(kind),
                                     C.byref(packet), C.byref(interval)), "GetPipeProperties")
            if kind.value == 3 and direction.value in pipes and packet.value >= REPORT_SIZE:
                pipes[direction.value].append(pipe)
        if len(pipes[0]) != 1 or len(pipes[1]) != 1:
            raise OSError("Expected one 63-byte-capable HID interrupt endpoint in each direction.")
        self._out_pipe, self._in_pipe = pipes[0][0], pipes[1][0]

        source = PTR()
        _checked(_method(interface, 4, I32, P(PTR))(C.byref(source)), "CreateInterfaceAsyncEventSource")
        stack.callback(native.cf_release, source)
        loop = native.current_loop()
        native.add_source(loop, source, native.default_mode)
        stack.callback(native.remove_source, loop, source, native.default_mode)
        self._read_async = _method(interface, 33, I32, U8, PTR, U32, CALLBACK, PTR)
        self._write_async = _method(interface, 34, I32, U8, PTR, U32, CALLBACK, PTR)
        self._abort = _method(interface, 28, I32, U8)

    def _transfer(self, start, pipe, buf, timeout):
        result = []

        @CALLBACK
        def finished(_context, status, transferred):
            result.append((status, transferred or 0))

        # IOKit does not apply its synchronous pipe timeouts to interrupt I/O.
        # Keep the buffer and callback live through close if abort is needed.
        self._pending = (buf, finished)
        try:
            _checked(start(pipe, buf, len(buf), finished, None), "Submitting HID transfer")
            deadline = monotonic() + timeout
            while not result and (remaining := deadline - monotonic()) > 0:
                self._native.run_loop(self._native.default_mode, remaining, True)
            if not result:
                raise TimeoutError("USB HID transfer timed out.")
        finally:
            if result:
                self._pending = None
            else:
                self._abort(pipe)
        status, transferred = result[0]
        _checked(status, "USB HID transfer")
        if transferred > len(buf):
            raise OSError("Invalid USB HID transfer length.")
        return transferred

    def write(self, report):
        return self._transfer(self._write_async, self._out_pipe, C.create_string_buffer(report, len(report)), 1)

    def read(self):
        buf = C.create_string_buffer(REPORT_SIZE)
        return buf.raw[:self._transfer(self._read_async, self._in_pipe, buf, 2)]


@contextmanager
def open_device(vendor_id, product_ids):
    native = _Native()
    matching = native.service_matching(b"IOUSBHostDevice")
    if not matching:
        raise OSError("Could not create the IOKit USB matcher.")
    iterator = U32()
    _checked(native.matching_services(0, matching, C.byref(iterator)), "Enumerating USB devices")
    with ExitStack() as stack:
        entries = stack.enter_context(native.entries(iterator.value))
        entry = only_target([e for e in entries if native.number(e, b"idVendor") == vendor_id
                             and native.number(e, b"idProduct") in product_ids])
        handle = stack.enter_context(native.interface(
            entry, "9dc7b7809ec011d4a54f000a27052861", "396104f7943d489390f169bd6cf5c2eb"))
        device = _Device(native, handle, vendor_id, product_ids, stack)
        yield device
