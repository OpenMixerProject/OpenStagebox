"""Offline Thumb/MMIO test. Requires clang, ld.lld, llvm-{objcopy,nm}, unicorn 2.
Run: python3 test_p0aja_io.py (does not access any device or use a live image).
"""
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2

HERE = Path(__file__).resolve().parent
ROM, RAM = 0x08002000, 0x20000000
RCC, PA, PC, AFIO, UART, SYST = 0x40021000, 0x40010800, 0x40011000, 0x40010000, 0x40004400, 0xe000e010


class IO(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory() as tmp:
            def run(*args):
                return subprocess.check_output(args, cwd=tmp, text=True)
            for src in ['p0aja_io.c', 'startup.S']:
                run('clang', '--target=arm-none-eabi', '-mcpu=cortex-m3', '-mthumb', '-Os', '-ffreestanding',
                    '-Wall', '-Wextra', '-Werror', '-c', HERE / src, '-o', src + '.o')
            run('ld.lld', '-T', HERE / 'application.ld', '--defsym=s16_controller_main=p0aja_io_init',
                'p0aja_io.c.o', 'startup.S.o', '-o', 'test.elf')
            run('llvm-objcopy', '-O', 'binary', 'test.elf', 'test.bin')
            cls.image = (Path(tmp) / 'test.bin').read_bytes()
            cls.syms = {name: int(addr, 16) for addr, _, name in
                        (line.split() for line in run('llvm-nm', 'test.elf').splitlines())}

    def setUp(self):
        self.u = u = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        for base, size in [(ROM, 0x4000), (RAM, 0x4000), (0x40000000, 0x22000), (0xe000e000, 0x1000)]:
            u.mem_map(base, size)
        u.mem_write(ROM, self.image)
        self.store(RCC, 0x02020002)
        self.store(RCC+4, 0x11c40a)  # stock PLL and prescalers, SWS=PLL
        self.done = self.cs = True
        self.tick_step = 9000  # one ms per VAL read; start close to counter wrap
        self.ticks = self.tick_reads = self.pa = self.miso = 0
        self.pc = 3
        self.phases, self.sent = [], bytearray()
        self.reply = 0xa57e02c1
        self.sr = 0xc0
        self.stall_after = None
        self.drop_cs_at = None
        self.acquisitions = []
        u.hook_add(UC_HOOK_MEM_READ, self.read, begin=0x40000000, end=0xe000efff)
        u.hook_add(UC_HOOK_MEM_WRITE, self.write, begin=0x40000000, end=0xe000efff)

    def store(self, addr, word):
        self.u.mem_write(addr, struct.pack('<I', word))

    def word(self, addr):
        return struct.unpack('<I', self.u.mem_read(addr, 4))[0]

    def call(self, name, *args):
        for r, value in zip([UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2], args):
            self.u.reg_write(r, value)
        end = ROM+0x3ffe
        self.u.reg_write(UC_ARM_REG_SP, RAM+0x4000)
        self.u.reg_write(UC_ARM_REG_LR, end | 1)
        self.u.emu_start(self.syms[name] | 1, end, count=500000)
        self.assertEqual(self.u.reg_read(UC_ARM_REG_PC), end, name + ' did not return')
        return self.u.reg_read(UC_ARM_REG_R0)

    def read(self, _, access, addr, size, value, data):
        if addr == SYST+8:
            self.tick_reads += 1
            self.ticks = (self.ticks-self.tick_step) & 0xffffff
            self.store(addr, self.ticks)
        elif addr == PA+8:
            self.store(addr, self.miso << 6 | int(self.cs and self.tick_reads != self.drop_cs_at))
        elif addr == PC+8:
            self.store(addr, self.done << 14)
        elif addr == UART:
            self.store(addr, self.sr)

    def write(self, _, access, addr, size, value, data):
        self.assertIn(addr, (SYST, SYST+4, SYST+8, RCC+0x18, RCC+0x10, RCC+0x1c,
                             PA, PA+16, PC, PC+4, PC+16, UART+4, UART+8, UART+12))
        if addr == PA:
            self.assertIn(value & 15, [4, 8])  # never drive flash nCS or MISO
            self.assertIn(value >> 24 & 15, [4, 8])
            if value >> 20 & 15 == 2:
                self.assertTrue(self.done and self.cs)
                self.acquisitions.append(self.tick_reads)
        elif addr == PC+16:
            self.assertFalse(value & (1 << (1+16) | 1 << 13 | 1 << (13+16)))
            if value == 1 << 16:
                self.assertEqual(self.pc & 3, 3)
                self.phases.append([])
            self.pc = (self.pc | (value & 0xffff)) & ~(value >> 16)
        elif addr == PA+16:
            old = self.pa
            self.pa = (old | (value & 0xffff)) & ~(value >> 16)
            if not self.pc & 1 and not old & 32 and self.pa & 32:
                bits = self.phases[-1]
                bits.append(int(bool(self.pa & 128)))
                self.miso = 1 if len(bits) == 1 else (self.reply >> (33-len(bits))) & 1
        elif addr == UART+12:
            self.assertEqual(self.word(PA) >> 8 & 15, 8)  # idle-high pull before UE
            self.assertTrue(self.pa & 4)
            self.assertEqual(value, 0x2008)
        elif addr == UART+4:
            self.sent.append(value)
            if len(self.sent) == self.stall_after:
                self.sr = 0  # no TXE or TC after this byte

    def test_phases_handoff_and_loss(self):
        self.drop_cs_at = 10
        self.assertEqual(self.call('p0aja_io_init'), 1)
        self.assertGreaterEqual(self.acquisitions[0] - self.drop_cs_at, 11)
        self.assertEqual(self.call('bus_read', 0, 0x01000010), self.reply)
        self.call('bus_write', 0, 0x1234567, 0xc9710e43)
        self.assertEqual([''.join(map(str, bits)) for bits in self.phases],
                         [f'{word:033b}' for word in [0x181000010, 0, 0x101234567, 0xc9710e43]])
        self.assertFalse(self.sent)
        self.done = False
        self.assertEqual(self.call('bus_read', 0, 1), 0)
        self.assertEqual(self.word(PA) & 0xf0f00000, 0x40400000)
        self.done = True
        self.assertFalse(self.call('p0aja_uart_send', RAM+0x100, 1))

    def test_reject_absent_cs(self):
        self.cs = False
        self.tick_step *= 100
        self.assertFalse(self.call('p0aja_io_init'))
        self.assertFalse(self.acquisitions)

    def test_reject_remap(self):
        self.store(AFIO+4, 8)
        self.assertFalse(self.call('p0aja_io_init'))
        self.assertEqual(self.word(PA), 0)

    def test_reject_clock_switch(self):
        self.store(RCC+4, 2)  # SW=PLL but SWS still HSI
        self.assertFalse(self.call('p0aja_io_init'))
        self.assertFalse(self.acquisitions)

    def test_millis_wrap(self):
        self.assertTrue(self.call('p0aja_io_init'))
        self.ticks = 9250
        before = self.call('p0aja_millis')  # VAL=250
        self.assertEqual(self.call('p0aja_millis') - before, 1)  # wraps through zero

    def test_uart_partial_timeout_and_recovery(self):
        self.assertTrue(self.call('p0aja_io_init'))
        data = RAM+0x1000
        self.u.mem_write(data, b'*1G70001#*1G70000#')
        self.stall_after = 2
        self.assertFalse(self.call('p0aja_uart_send', data, 9))
        self.assertEqual(self.sent, b'*1')
        self.assertEqual(self.word(UART+8), 938)
        self.sr = 0x80  # TXE alone is insufficient for recovery
        self.assertFalse(self.call('p0aja_uart_send', data+9, 9))
        self.assertEqual(self.sent, b'*1')
        self.sr = 0xc0
        self.assertTrue(self.call('p0aja_uart_send', data+9, 9))
        self.assertEqual(self.sent, b'*1*1G70000#')

    def test_uart_final_tc_and_hsi(self):
        self.store(RCC+4, 0)
        self.tick_step = 1000
        self.assertTrue(self.call('p0aja_io_init'))
        self.sr = 0x80
        self.assertFalse(self.call('p0aja_uart_send', RAM+0x100, 1))
        self.assertEqual(self.word(UART+8), 208)
        self.assertEqual(len(self.sent), 1)


if __name__ == '__main__':
    unittest.main()
