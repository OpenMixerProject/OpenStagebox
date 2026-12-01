"""Boot the production Thumb images; substitute only physical I/O and time.

The peer supplies Ethernet frames. The register model has no OCP.1 decoder:
it holds packet bytes, route RAM and the board readiness/lease bits.
"""
from pathlib import Path
from struct import pack, unpack, unpack_from
import unittest

from elftools.elf.elffile import ELFFile
from unicorn import (Uc, UC_ARCH_ARM, UC_MODE_MCLASS, UC_MODE_THUMB, UC_HOOK_CODE,
                     UC_PROT_READ, UC_PROT_EXEC)
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_LR, UC_ARM_REG_PC, UC_CPU_ARM_CORTEX_M3)
from check_image import APP, APP_LIMIT, SRAM, STACK_TOP, VTOR, check_layout

BUILD = Path(__file__).resolve().parent / 'build'
EXT = 0x01000000


def checksum(b):
    if len(b) % 2:
        b += b'\0'
    total = sum(unpack(f'!{len(b)//2}H', b))
    while total > 65535:
        total = (total & 65535) + (total >> 16)
    return 65535 - total


def request(handle, ono, arg=b'', level=5, method=None, nparams=None):
    method = method if method is not None else 2 if arg else 1
    cmd = pack('!IIIHHB', 17+len(arg), handle, ono, level, method, bool(arg) if nparams is None else nparams) + arg
    pdu = pack('!BHIBH', 59, 4, 9+len(cmd), 1, 1) + cmd
    addresses = bytes([192,168,1,1, 192,168,1,17])
    udp = pack('!HHHH', 50000, 65000, 8+len(pdu), 0) + pdu
    cs = checksum(addresses + pack('!HH', 17, len(udp)) + udp)
    udp = udp[:6] + pack('!H', cs or 65535) + pdu
    ip = pack('!BBHHHBBH', 0x45, 0, 20+len(udp), 0, 0x4000, 64, 17, 0) + addresses
    return bytes.fromhex('0200000000110200000000010800') + ip[:10] + pack('!H', checksum(ip)) + ip[12:] + udp


class Board:
    def __init__(self, frames, profile='aes70', ready=True, fault=None, expected_replies=None):
        self.frames = list(frames)
        self.expected_replies = len(self.frames) if expected_replies is None else expected_replies
        self.rx = self.tx = b''
        self.event = self.now = 0
        self.ready = self.lease = ready  # preexisting lease across MCU reset
        self.fault = fault
        self.cards, self.writes, self.results = [], [], []
        self.pages = {2: bytearray([255]*60), 3: bytearray([255]*17)}
        name = BUILD / ('p0aja-' + profile)
        image = name.with_suffix('.bin').read_bytes()
        with name.with_suffix('.elf').open('rb') as f:
            sym = check_layout(ELFFile(f), image)
        u = self.u = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        u.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M3)
        u.mem_map(APP, APP_LIMIT-APP)
        u.mem_write(APP, image)
        u.mem_protect(APP, APP_LIMIT-APP, UC_PROT_READ | UC_PROT_EXEC)
        u.mem_map(SRAM, STACK_TOP-SRAM)
        u.mem_write(SRAM, bytes([0xa5])*(STACK_TOP-SRAM))
        u.mem_map(VTOR & ~4095, 4096)
        for name, fn in [('phase', self.phase), ('p0aja_millis', self.tick),
                         ('p0aja_io_init', lambda *_: 1), ('p0aja_uart_send', self.uart)]:
            def hook(u, _addr, _size, fn):
                value = fn(*(u.reg_read(r) for r in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2)))
                u.reg_write(UC_ARM_REG_R0, value)
                u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))
            addr = sym[name] & ~1
            u.hook_add(UC_HOOK_CODE, hook, fn, begin=addr, end=addr)
        park = sym['s16_park'] & ~1
        u.emu_start(unpack_from('<I', image, 4)[0], park, count=4000000)
        assert u.reg_read(UC_ARM_REG_PC) == park, 'runtime did not park on injected loss'

    def tick(self, *_):
        self.now += 1
        assert self.now < 3000
        return self.now

    def uart(self, addr, length, _):
        self.cards.append(bytes(self.u.mem_read(addr, length)))
        if self.fault == 'UART' and self.cards[-1] == b'*1G00110#':
            return 0
        return 1

    def phase(self, command, word, ptr):
        if command:
            self.selector = word
            return 1
        if self.selector >> 31:
            assert ptr and not word
            value = self.read(self.selector & 0x7fffffff)
            self.u.mem_write(ptr, pack('<I', value))
            return 1
        assert not ptr
        return self.write(self.selector - EXT, word)

    def read(self, sel):
        if sel == 0x10:
            return 0x80030002
        off = sel - EXT
        if off == 14:  # drop HA01 at the end to terminate the device loop
            return 0x48413031 if len(self.results) < self.expected_replies else 0
        if off == 1:
            return self.ready | self.lease << 1 | (self.ready and self.lease) << 2
        if off == 17:
            if not self.rx and self.frames:
                self.rx = self.frames.pop(0)
            return (0x101 if self.rx else 0) | self.event
        if off == 20:
            return self.rx[self.index]
        return {0: 0x53313601, 16: 0x504b5401, 18: len(self.rx)}[off]

    def write(self, off, v):
        if off in (2, 3, 4):
            self.writes.append((off, v))
            if off == 4:
                assert v in (0, 1) and (not v or self.ready)
                if not (self.fault == 'stuck lease' and not v):
                    self.lease = bool(v)
            else:
                assert not self.lease
                idx = v >> 8
                assert off != 2 or idx < 28 or 32 <= idx < 60
                if self.fault == 'write' and off == 3 and len(self.cards) and idx == 9:
                    return 0
                self.pages[off][idx] = v & 255
        elif off == 19:
            self.index = v
        elif off == 24:
            assert v == 1
            self.rx = b''
        elif off == 17:
            assert v == 2
        elif off == 25:
            self.tx += bytes([v])
        elif off == 26 and v == 4:
            self.event = 0
        elif off == 26 and v == 2:
            self.tx = b''
        elif off == 26 and v == 0x101:
            self.results.append((self.tx, bytes(self.pages[2]), bytes(self.pages[3]),
                                 self.lease, len(self.writes)))
            self.event = 0x230
            if self.fault == 'lease loss' and self.lease:
                self.lease = False
            if self.fault == 'readiness loss' and self.lease:
                self.ready = self.lease = False
        else:
            raise AssertionError((off, v))
        return 1


class Application(unittest.TestCase):
    def test_discover_subscribe_and_remove(self):
        from test_oca_discovery import frame, words, SERVICE
        # Long multi-question query exercises the large-packet mailbox path.
        questions = (b'\x09unrelated\x05local\0'+words(1,1))*3 + SERVICE+words(12,1)
        query = frame(words(0,0,4,0,0,0)+questions)
        callback = pack('!IHH', 123, 2, 7)
        sub = pack('!II', 1007, 0x10001) + callback
        frames = [query, request(1,4,sub+words(1)+b'x\x01'+words(0),3,1,5),
                  request(2,1007,b'\x0b'), request(3,4,sub,3,2,2),
                  request(4,1007,b'\x07'), request(5,1007)]
        b = Board(frames, expected_replies=7)
        replies = [r[0] for r in b.results]
        self.assertIn(SERVICE, replies[0][54:])
        self.assertEqual([p[49] for p in replies[1:]], [3,3,2,3,3,3])
        self.assertEqual([p[60] for p in replies[1:] if p[49]==3], [0]*5)
        self.assertEqual(replies[3][56:], callback+b'\x02\0\x01x'+sub[:8]+pack('!I',0x50001)+b'\x0b\x01')
        self.assertEqual(replies[-1][62],7)

    def test_combined(self):
        group = bytes.fromhex('ef12345a')
        cmds = [(100, b'', 3, 5), (1007, b'\x0b'), (1039, b''), (1069, pack('!H',5011)),
                (1068, bytes.fromhex('ef456701')), (1071, pack('!H',5012)),
                (1070, bytes.fromhex('ef456702')), (1067, pack('!H',5012)), (1066, group),
                (1066, group), (1065, b'\x05'), (1072, b''), (1073, b''),
                (1066, bytes(4)), (1070, bytes(4)), (1068, bytes(4))]
        frames = [request(i+1, *args) for i, args in enumerate(cmds)]
        frames[9] = frames[8]  # network retry, not another mutation
        b = Board(frames)
        self.assertEqual(len(b.results), len(frames))
        for i, (resp, _, _, _, _) in enumerate(b.results):
            self.assertEqual(resp[:14], frames[i][6:12] + frames[i][:6] + b'\x08\x00')
            self.assertEqual(resp[34:38], pack('!HH', 65000, 50000))
            self.assertEqual(resp[49], 3)
            self.assertEqual(resp[56:60], frames[i][56:60])
            self.assertEqual(resp[60], {10:8, 11:8, 12:5}.get(i,0))
            self.assertEqual(checksum(resp[14:34]), 0)
            self.assertEqual(checksum(resp[26:34] + pack('!HH',17,len(resp)-34) + resp[34:]), 0)
        self.assertEqual(b.results[0][0][62:64], pack('!H',73))
        empty_tx = bytes(28) + bytes([255]*4) + bytes(28)
        self.assertEqual(b.results[0][1:4], (empty_tx, bytes(17), False))
        self.assertEqual(b.results[2][0][62], 11)
        self.assertIn(b'*1G00110#', b.cards)
        _, tx, rx, live, _ = b.results[8]
        self.assertTrue(live)
        for slot in (0,1):
            addr = 32*slot
            self.assertEqual(tx[addr:addr+28], bytes([slot,239,69,103,1+slot,8,48]) +
                             bytes(range(slot*8,slot*8+8)) + b'\0' + pack('!I',0xa1b2c301+slot) +
                             bytes(6) + pack('!H',5011+slot))
        self.assertEqual(rx, group + pack('!H',5012) + bytes(range(8)) + bytes([8,96,48]))
        self.assertEqual(b.results[8], b.results[9])  # response, pages and write count
        self.assertEqual(b.results[13][2], bytes(17))
        self.assertTrue(b.results[13][3])  # captures remain live
        self.assertFalse(b.results[-1][3])
        self.assertEqual(b.results[-1][1], empty_tx)

    def test_isolation_and_fail_closed(self):
        frames = [request(1, 1066, bytes.fromhex('ef12345a')), request(2, 1064, b'\1')]
        preamp = Board(frames, profile='preamp', ready=False)
        self.assertEqual([r[0][60] for r in preamp.results], [8,8])
        self.assertFalse(preamp.writes)
        staging = Board(frames, ready=False)
        self.assertEqual([r[0][60] for r in staging.results], [0,8])
        self.assertFalse(any(r[3] for r in staging.results))
        self.assertNotIn((4,1), staging.writes)
        for fault in ('write', 'stuck lease', 'lease loss', 'readiness loss'):
            with self.subTest(fault=fault):
                b = Board(frames, fault=fault)
                loss = fault.endswith('loss')
                self.assertEqual(len(b.results), int(loss))
                self.assertEqual(b.writes.count((4,1)), int(loss))
                self.assertEqual(b.writes[-1], (4,0))
                if fault == 'stuck lease':
                    self.assertEqual(b.writes, [(4,0)])
                    self.assertFalse(b.cards)

        b = Board([frames[0], request(2, 1007, b'\x0b')], fault='UART')
        self.assertEqual([r[3] for r in b.results], [True])  # no false success
        self.assertEqual(b.writes[-1], (4,0))
        self.assertEqual(b.cards[-16:], b.cards[2:18])  # all-off sweep
