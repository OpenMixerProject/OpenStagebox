"""Drive the CLI through real UDP sockets against the firmware's OCP.1 model."""

import ctypes
from pathlib import Path
import socket
import subprocess
import sys
import unittest


HERE = Path(__file__).resolve().parent


class PreampCliTest(unittest.TestCase):
    def test_gain_and_phantom(self):
        model = ctypes.CDLL(str(HERE / 'build/lib-s16-oca.so'))
        model.s16_oca_pdu.argtypes = (ctypes.c_void_p, ctypes.c_size_t,
                                      ctypes.c_void_p, ctypes.c_size_t)
        model.s16_oca_pdu.restype = ctypes.c_size_t
        model.s16_oca_reset()
        model.s16_oca_board_profile(ctypes.c_bool(False))
        out = ctypes.create_string_buffer(1472)

        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as peer:
            peer.bind(('127.0.0.1', 0))
            peer.settimeout(2)
            cli = [sys.executable, str(HERE.parent / 's16-preamp.py'),
                   '127.0.0.1', '--port', str(peer.getsockname()[1])]

            def run(args, commands, drop_first_reply=False):
                with subprocess.Popen(cli + args, text=True, stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE) as proc:
                    try:
                        for index in range(commands):
                            data, addr = peer.recvfrom(1472)
                            size = model.s16_oca_pdu(data, len(data), out, len(out))
                            self.assertGreater(size, 0)
                            if index == 0 and drop_first_reply:
                                self.assertEqual(peer.recvfrom(1472), (data, addr))
                            peer.sendto(out.raw[:size], addr)
                        stdout, stderr = proc.communicate(timeout=2)
                        self.assertEqual(proc.returncode, 0, stderr)
                        return stdout
                    finally:
                        if proc.poll() is None:
                            proc.kill()

            denied = subprocess.run(cli + ['phantom', '16', 'on'], text=True,
                                    capture_output=True, timeout=2)
            self.assertEqual(denied.returncode, 2)
            self.assertIn('--confirm-48v', denied.stderr)

            self.assertRegex(run(['gain', '16', '19'], 5, drop_first_reply=True),
                             r'16\s+19 \(0–19\)\s+0\s+off\s+off')
            self.assertRegex(run(['phantom', '16', 'on', '--confirm-48v'], 5),
                             r'16\s+19 \(0–19\)\s+0\s+on\s+off')
            model.s16_oca_poll(1000)
            self.assertRegex(run(['status', '16'], 4),
                             r'16\s+19 \(0–19\)\s+19\s+on\s+on')
            self.assertRegex(run(['phantom', '16', 'off'], 5),
                             r'16\s+19 \(0–19\)\s+19\s+off\s+on')
            self.assertRegex(run(['status', '1'], 4),
                             r'\b1\s+0 \(0–19\)\s+0\s+off\s+off')


if __name__ == '__main__':
    unittest.main()
