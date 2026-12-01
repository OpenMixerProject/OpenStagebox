"""Host-only wire tests. Run: python3 test_oca_discovery.py"""
import ctypes as C
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
BOARD = bytes.fromhex('020000000011'); IP = bytes([192, 168, 1, 17])
CLIENT = bytes.fromhex('020000000099'); SRC = bytes([192, 168, 1, 99])
GROUP = bytes.fromhex('01005e0000fb'); MIP = bytes([224, 0, 0, 251])
SERVICE = b'\x04_oca\x04_udp\x05local\0'
INSTANCE = b'\x03S16' + SERVICE
HOST = b'\x03s16\x05local\0'


def words(*ns):
    return struct.pack('!' + 'H' * len(ns), *ns)


def checksum(data):
    if len(data) % 2:
        data += b'\0'
    s = sum(v for v, in struct.iter_unpack('!H', data))
    while s > 65535:
        s = (s & 65535) + (s >> 16)
    return s ^ 65535


def frame(dns, port=5353, direct=False, dstport=5353):
    dst = IP if direct else MIP
    length = len(dns) + 8
    ip = b'E\0' + words(length + 20, 0, 0) + bytes([255, 17, 0, 0]) + SRC + dst
    udp = words(port, dstport, length, 0) + dns
    uc = checksum(SRC + dst + words(17, length) + udp)
    return ((BOARD if direct else GROUP) + CLIENT + words(0x0800) + ip[:10] +
            words(checksum(ip)) + ip[12:] + udp[:6] + words(uc or 65535) + dns)


def rr(name, kind, rrclass, ttl, data):
    return name + struct.pack('!HHIH', kind, rrclass, ttl, len(data)) + data


FIXTURE = '''
#include "oca_discovery.h"
#include <assert.h>
#include <string.h>
bool dispatch(const uint8_t *f, size_t n, uint16_t version, uint8_t *tx, size_t cap, size_t *written) {
    struct s16_oca_udp peer = {.mac = {2,0,0,0,0,17}, .ip = 0xc0a80111, .port = 65000,
                                .peer_ip = 0xc0a80101, .peer_port = 50000};
    unsigned char before[sizeof peer];
    memcpy(before, &peer, sizeof peer);
    bool used = s16_oca_discovery_dispatch(&peer, version, f, n, 1, tx, cap, written);
    assert(!memcmp(before, &peer, sizeof peer));
    return used;
}
'''


class Discovery(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        lib = Path(tmp.name) / 'discovery.so'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
                        'oca_discovery.c', '-x', 'c', '-', '-o', lib], check=True,
                       cwd=HERE, input=FIXTURE, text=True)
        cls.dispatch = C.CDLL(str(lib)).dispatch
        cls.dispatch.argtypes = [C.c_void_p, C.c_size_t, C.c_uint16, C.c_void_p, C.c_size_t, C.POINTER(C.c_size_t)]
        cls.dispatch.restype = C.c_bool

    def run_frame(self, packet, cap=1518, version=4):
        tx = C.create_string_buffer(cap + 1); tx[cap] = b'!'
        size = C.c_size_t(9999)
        consumed = self.dispatch(packet, len(packet), version, tx, cap, C.byref(size))
        self.assertLessEqual(size.value, cap)
        self.assertEqual(tx[cap], b'!')
        return consumed, tx.raw[:size.value]

    def test_arp(self):
        common = words(1, 0x800) + b'\x06\x04'
        req = b'\xff'*6 + CLIENT + words(0x806) + common + words(1) + CLIENT + SRC + bytes(6) + IP
        expected = CLIENT + BOARD + words(0x806) + common + words(2) + BOARD + IP + CLIENT + SRC
        self.assertEqual(self.run_frame(req.ljust(60, b'\0')), (True, expected))
        self.assertEqual(self.run_frame(req[:-1] + b'\xff'), (False, b''))

    def test_browse(self):
        for port, direct, qu in [(5353, False, False), (5353, False, True),
                                 (5353, True, False), (53000, False, False)]:
            legacy = port != 5353
            question = SERVICE.upper() + words(12, 0x8001 if qu else 1)
            query = words(0x1234, 0, 1, 0, 0, 0) + question
            claimed, reply = self.run_frame(frame(query, port, direct))
            self.assertTrue(claimed)
            uni = legacy or direct or qu
            self.assertEqual(reply[:14], (CLIENT if uni else GROUP) + BOARD + words(0x800))
            self.assertEqual(reply[26:34], IP + (SRC if uni else MIP))
            self.assertEqual(reply[22:24], bytes([255, 17]))
            self.assertEqual(checksum(reply[14:34]), 0)
            self.assertEqual(reply[16:18], words(len(reply)-14))
            self.assertEqual(reply[34:40], words(5353, port, len(reply)-34))
            self.assertNotEqual(reply[40:42], bytes(2))
            self.assertEqual(checksum(reply[26:34] + words(17, len(reply)-34) + reply[34:]), 0)
            head = words(0x1234 if legacy else 0, 0x8400, int(legacy), 1, 0, 3)
            cls = 1 if legacy else 0x8001
            ttl = 10 if legacy else 120
            records = (rr(SERVICE, 12, 1, 10 if legacy else 4500, INSTANCE) +
                       rr(INSTANCE, 33, cls, ttl, words(0, 0, 65000) + HOST) +
                       rr(INSTANCE, 16, cls, 10 if legacy else 4500, b'\x09txtvers=1\x0bprotovers=4') +
                       rr(HOST, 1, cls, ttl, IP))
            self.assertEqual(reply[42:], head + (question if legacy else b'') + records)

    def test_resolve(self):
        for owner, kind, additional, data in [
            (HOST, 1, 0, IP), (INSTANCE, 16, 0, b'\x09txtvers=1\x0fprotovers=65535'),
            (INSTANCE, 33, 1, words(0, 0, 65000) + HOST)]:
            req = words(0, 0, 1, 0, 0, 0) + owner + words(kind, 1)
            _, reply = self.run_frame(frame(req), version=65535)
            expected = rr(owner, kind, 0x8001, 4500 if kind == 16 else 120, data)
            if additional:
                expected += rr(HOST, 1, 0x8001, 120, IP)
            self.assertEqual(reply[42:], words(0, 0x8400, 0, 1, 0, additional) + expected)

    def test_compressed_questions_and_known_answers(self):
        q = SERVICE + words(12, 1)
        pointer = b'\xc0\x0c'
        known = rr(pointer, 12, 1, 2250, b'\x03s16' + pointer)
        req = words(0, 0, 1, 1, 0, 0) + q + known
        self.assertEqual(self.run_frame(frame(req)), (True, b''))
        stale = rr(pointer, 12, 1, 2249, b'\x03s16' + pointer)
        self.assertTrue(self.run_frame(frame(words(0, 0, 1, 1, 0, 0) + q + stale))[1])
        req = words(0, 0, 2, 0, 0, 0) + q + b'\x03S16' + pointer + words(255, 0x8001)
        _, reply = self.run_frame(frame(req))
        self.assertEqual(reply[:6], GROUP)  # mixed QM/QU, one multicast reply
        self.assertEqual(reply[42:54], words(0, 0x8400, 0, 3, 0, 1))

    def test_bounded_and_unrelated(self):
        q = HOST + words(1, 1)
        req = words(0, 0, 1, 0, 0, 0) + q
        _, full = self.run_frame(frame(req))
        for cap in range(len(full)):
            self.assertEqual(self.run_frame(frame(req), cap), (True, b''))
        for cut in range(len(req)):
            self.assertEqual(self.run_frame(frame(req[:cut])), (True, b''))
        for tail in [b'\xc0', b'\xc0\x00', b'\xc0\xff', b'\xff\xff', b'\x40', b'\x80',
                     b'\xc0' + bytes([12 + len(q)]), (b'\x3f' + b'a'*63)*4 + b'\0']:
            malformed = words(0, 0, 2, 0, 0, 0) + q + tail + words(1, 1)
            self.assertEqual(self.run_frame(frame(malformed)), (True, b''))
        for malformed in [words(0, 0, 1, 1, 0, 0) + q, req + b'\xff',
                          words(0, 0x8400, 1, 0, 0, 0) + q, words(0, 0, 1, 0, 0, 0) + HOST + words(28, 1)]:
            self.assertEqual(self.run_frame(frame(malformed)), (True, b''))
        for idx in [24, 40]:  # corrupt IPv4 / UDP checksum
            pkt = bytearray(frame(req)); pkt[idx] ^= 1
            self.assertEqual(self.run_frame(bytes(pkt)), (True, b''))
        for port in [319, 320, 65000]:
            self.assertEqual(self.run_frame(frame(req, dstport=port, direct=True)), (False, b''))

    def test_query_flags(self):
        q = HOST + words(1, 1)
        for port, flags, expected in [(5353, 0x0580, 0x8400), (53000, 0x0100, 0x8500)]:
            _, reply = self.run_frame(frame(words(123, flags, 1, 0, 0, 0) + q, port=port))
            self.assertEqual(reply[44:46], words(expected))


if __name__ == '__main__':
    unittest.main()
