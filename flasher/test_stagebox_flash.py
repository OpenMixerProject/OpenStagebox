import unittest
from contextlib import contextmanager, redirect_stderr, redirect_stdout
from hashlib import sha256
from io import StringIO
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import Mock, patch
from zipfile import ZipFile

import stagebox_flash as flasher
from stagebox_usb import only_target, open_device


class FlasherTest(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "updater.zip"
        self.frames = []
        self.device = Mock()
        self.device.bootloader_marker.return_value = "FW"
        self.device.write.side_effect = self.capture
        self.device.read.side_effect = self.ack
        self.candidates = [0xF7]

    def capture(self, report):
        self.frames.append(report)
        return len(report)

    def ack(self):
        return b"F+" + self.frames[-1][2:4] + bytes(59)

    def make_package(self, model):
        if model == "S16":
            spans, mcu_offset, mcu_length = [(0x8060, 0x7C838), (0x848A0, 0x8E422)], 0x112CE0, 0x4000
        else:
            spans, mcu_offset, mcu_length = [(0x8060, 0x7CF08), (0x84F80, 0x8E423)], 0x1133C0, 0x3000
        data = bytearray(b"\x55" * (mcu_offset + mcu_length))
        for (offset, size), value in zip(spans, (b"X", b"L")):
            data[offset:offset + size] = value * size
        data[mcu_offset:] = model.encode() + b"M" * (mcu_length - len(model))
        with ZipFile(self.path, "w") as archive:
            archive.writestr("install/firmware.exe", data)
            archive.writestr("__MACOSX/install/._firmware.exe", b"not the updater")
        return {sha256(data).hexdigest(): (model, mcu_offset, mcu_length)}

    def run_cli(self, *args):
        out, err = StringIO(), StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            status = flasher.main(args)
        return status, out.getvalue(), err.getvalue()

    @contextmanager
    def open_fake(self, vendor, product_ids):
        self.device.pid = only_target([pid for pid in self.candidates if pid in product_ids])
        yield self.device

    def run_with_fake_usb(self, command):
        with patch.object(flasher, "open_device", self.open_fake):
            return self.run_cli(command, str(self.path))

    def test_selects_all_four_pairs_and_sends_restart_last(self):
        cases = [(0xD2, "S16", b"X", 510008, 8), (0xF6, "S16", b"L", 582690, 8),
                 (0xD6, "S32", b"X", 511752, 6), (0xF7, "S32", b"L", 582691, 6)]
        for pid, model, fpga_value, size, mcu_pages in cases:
            with self.subTest(pid=pid), patch.object(flasher, "PACKAGES", self.make_package(model)):
                self.frames.clear()
                self.candidates = [pid]
                status, _, err = self.run_with_fake_usb("flash")
                self.assertEqual(status, 0, err)
                self.assertEqual(self.frames[-1], b"F*G\0\xff" + bytes(58))
                pages = {}
                for start in range(0, len(self.frames) - 1, 36):
                    reports = self.frames[start:start + 36]
                    address = int.from_bytes(reports[0][2:4], "little")
                    self.assertNotIn(address, pages)
                    pages[address] = b"".join(r[5:62] for r in reports)[:2048]
                fpga_pages = (size + 4 + 2047) // 2048
                self.assertEqual(list(pages), list(range(0x1000, 0x1000 + fpga_pages))
                                 + list(range(4, 4 + mcu_pages)))
                fpga = b"".join(pages[i + 0x1000] for i in range(fpga_pages))
                self.assertEqual(fpga, size.to_bytes(4, "big") + fpga_value * size
                                 + bytes(fpga_pages * 2048 - size - 4))
                mcu = b"".join(pages[i + 4] for i in range(mcu_pages))
                self.assertEqual(mcu, model.encode() + b"M" * (mcu_pages * 2048 - 3))

    def test_check_and_rejections_send_no_reports(self):
        with patch.object(flasher, "PACKAGES", self.make_package("S32")):
            self.device.prepare.side_effect = OSError("The HID interface cannot be claimed")
            self.assertEqual(self.run_with_fake_usb("check")[0], 0)
            for candidates, marker, message in [
                ([0xD2], "FW", "package is for S32"),
                ([0xF6], "FW", "package is for S32"),
                ([0xF7], "S32", "USB string #4"),
                ([0xD6, 0xF7], "FW", "Multiple"),
                ([0x99], "FW", "No supported"),
            ]:
                with self.subTest(candidates=candidates, marker=marker):
                    self.candidates = candidates
                    self.device.bootloader_marker.return_value = marker
                    status, _, err = self.run_with_fake_usb("flash")
                    self.assertEqual(status, 1)
                    self.assertIn(message, err)
        status, _, err = self.run_with_fake_usb("flash")
        self.assertEqual(status, 1)
        self.assertIn("Unrecognized updater", err)
        self.assertEqual(self.frames, [])

    def test_aborts_on_wrong_page_ack_or_short_write(self):
        with patch.object(flasher, "PACKAGES", self.make_package("S32")):
            self.device.read.side_effect = lambda: b"F+\x01\x10" + bytes(59)
            status, _, err = self.run_with_fake_usb("flash")
            self.assertEqual(status, 1)
            self.assertIn("Page 0x1000: Missing or incorrect ACK", err)
            self.assertEqual(len(self.frames), 36)
            self.frames.clear()
            self.device.write.side_effect = lambda report: self.capture(report) - 1
            status, _, err = self.run_with_fake_usb("flash")
            self.assertEqual(status, 1)
            self.assertIn("Short USB HID write", err)
            self.assertEqual(len(self.frames), 1)

    def test_page_reports_match_stock_protocol(self):
        payload = bytes((i * 7 + (i >> 3)) & 0xFF for i in range(2048))
        flasher.flash_image(self.capture, lambda: b"F+\x34\x12" + bytes(59), 0x1234, payload)
        # Golden digest obtained by executing flash2k in both stock v3.1 EXEs.
        self.assertEqual(sha256(b"".join(self.frames)).hexdigest(),
                         "474aa20d83ae85788b549f34fe866a68141dc82a90811ca53557175b468bbeff")

    def test_rechecks_bootloader_after_claim_before_writing(self):
        with patch.object(flasher, "PACKAGES", self.make_package("S32")):
            self.device.bootloader_marker.side_effect = ["FW", "app"]
            status, _, err = self.run_with_fake_usb("flash")
            self.assertEqual(status, 1)
            self.assertIn("USB string #4", err)
            self.assertEqual(self.frames, [])

    def test_native_backend_loads_and_enumerates(self):
        # An empty allowlist guarantees this only enumerates, even on a bench with hardware attached.
        with self.assertRaisesRegex(OSError, "No supported USB stagebox"):
            with open_device(flasher.VID, ()):
                self.fail("Opened a USB device with an empty allowlist")
