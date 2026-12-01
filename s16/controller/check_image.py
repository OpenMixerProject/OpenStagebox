"""Check the raw application and execute its reset path with no board MMIO."""

from pathlib import Path
from struct import pack, unpack, unpack_from
import sys

from elftools.elf.elffile import ELFFile
from unicorn import (
    Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE,
    UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MEM_WRITE, UC_PROT_READ, UC_PROT_EXEC,
)
from unicorn.arm_const import (
    UC_CPU_ARM_CORTEX_M3, UC_ARM_REG_CONTROL, UC_ARM_REG_MSP, UC_ARM_REG_PSP,
    UC_ARM_REG_SP, UC_ARM_REG_PRIMASK, UC_ARM_REG_PC, UC_ARM_REG_LR,
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
)

APP, SRAM, STACK_TOP = 0x08002000, 0x20000000, 0x20004000
APP_LIMIT = APP + 0x4000
VTOR = 0xE000ED08
HANDOFF = 0x08000000


def check_layout(elf, image):
    assert elf.elfclass == 32 and elf.little_endian
    assert elf["e_machine"] == "EM_ARM" and elf["e_type"] == "ET_EXEC"
    assert elf.get_section_by_name(".dynamic") is None
    symbols = list(elf.get_section_by_name(".symtab").iter_symbols())
    assert all(s["st_shndx"] != "SHN_UNDEF" for s in symbols if s.name)
    sym = {s.name: s["st_value"] for s in symbols if s.name}
    vectors = elf.get_section_by_name(".vectors")
    assert (vectors["sh_addr"], vectors["sh_size"]) == (APP, 0xE0)
    assert vectors.data() == image[:0xE0]
    stack, reset, *handlers = unpack_from("<56I", image)
    assert stack == STACK_TOP
    assert reset == sym["Reset_Handler"] == elf["e_entry"]
    assert reset & 1 and APP + 0xE0 <= reset < APP + len(image)
    assert sym["Unexpected_Handler"] & 1
    for slot, handler in enumerate(handlers, 2):
        assert handler == (0 if slot in (7, 8, 9, 10, 13) else sym["Unexpected_Handler"])

    cursor = APP
    for seg in sorted(elf.iter_segments(type="PT_LOAD"), key=lambda s: s["p_paddr"]):
        addr, size, vaddr, memsize = (seg[k] for k in ("p_paddr", "p_filesz", "p_vaddr", "p_memsz"))
        if size:
            assert cursor <= addr < addr + size <= APP_LIMIT
            assert image[addr - APP:addr + size - APP] == seg.data()
            assert not any(image[cursor - APP:addr - APP])
            cursor = addr + size
        if seg["p_flags"] & 2:
            assert SRAM <= vaddr <= vaddr + memsize <= sym["__stack_limit"] < STACK_TOP
        else:
            assert addr == vaddr and size == memsize
    assert cursor == APP + len(image)

    data_start, data_end = sym["__data_start"], sym["__data_end"]
    bss_start, bss_end = sym["__bss_start"], sym["__bss_end"]
    assert SRAM <= data_start < data_end <= bss_start < bss_end <= sym["__stack_limit"]
    data_offset = sym["__data_load"] - APP
    assert 0xE0 <= data_offset <= len(image) - (data_end - data_start)
    assert elf.get_section_by_name(".data").data() == image[data_offset:data_offset + data_end - data_start]
    assert elf.get_section_by_name(".bss")["sh_type"] == "SHT_NOBITS"
    return sym


def run_image(image, sym, entry, *, vector_handoff=False, dirty_handoff=False, reset=True):
    cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    cpu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M3)
    cpu.mem_map(APP, APP_LIMIT - APP)
    cpu.mem_write(APP, image)
    cpu.mem_protect(APP, APP_LIMIT - APP, UC_PROT_READ | UC_PROT_EXEC)
    if vector_handoff:
        # Synthetic caller only: load the initial MSP and BX to the reset vector.
        # ldr r0, app ; ldr r1, [r0] ; msr msp, r1 ; ldr r1, [r0,#4] ; bx r1
        stub = pack("<8HI", 0x4803, 0x6801, 0xf381, 0x8808, 0x6841, 0x4708, 0, 0, APP)
        cpu.mem_map(HANDOFF, 0x1000)
        cpu.mem_write(HANDOFF, stub)
        cpu.mem_protect(HANDOFF, 0x1000, UC_PROT_READ | UC_PROT_EXEC)
    cpu.mem_map(SRAM, STACK_TOP - SRAM)
    cpu.mem_write(SRAM, bytes([0xA5]) * (STACK_TOP - SRAM))
    cpu.mem_map(VTOR & ~0xFFF, 0x1000)  # Record the core write, not a model of the SCB.
    cpu.reg_write(UC_ARM_REG_MSP, SRAM + 0x808 if dirty_handoff or vector_handoff else STACK_TOP)
    if dirty_handoff:
        cpu.reg_write(UC_ARM_REG_PSP, SRAM + 0x404)
        cpu.reg_write(UC_ARM_REG_CONTROL, 2)

    data_start, data_end = sym["__data_start"], sym["__data_end"]
    bss_start, bss_end = sym["__bss_start"], sym["__bss_end"]
    mmio, reached, handoff_reads = [], [], []

    def memory_access(uc, access, addr, size, value, __):
        pc = uc.reg_read(UC_ARM_REG_PC)
        if vector_handoff and HANDOFF <= pc < HANDOFF + 12:
            assert access != UC_MEM_WRITE and size == 4
            handoff_reads.append(addr)
            return
        if APP <= addr < addr + size <= APP_LIMIT:
            assert access != UC_MEM_WRITE
        elif SRAM <= addr < addr + size <= STACK_TOP:
            assert reset and (data_start <= addr < addr + size <= bss_end
                              or sym["__stack_limit"] <= addr < addr + size <= STACK_TOP), hex(addr)
        else:
            mmio.append((access, addr, size, value))

    def at_main_or_park(uc, addr, _size, _user):
        if vector_handoff and addr == (entry & ~1):
            assert handoff_reads == [HANDOFF + 16, APP, APP + 4]
            assert uc.reg_read(UC_ARM_REG_MSP) == STACK_TOP
            reached.append("vector-entry")
        if addr == (sym["s16_controller_main"] & ~1):
            reached.append("main")
            assert uc.reg_read(UC_ARM_REG_SP) == uc.reg_read(UC_ARM_REG_MSP) == STACK_TOP
            assert uc.reg_read(UC_ARM_REG_CONTROL) == 0
            assert uc.reg_read(UC_ARM_REG_PRIMASK) == 1
            offset = sym["__data_load"] - APP
            assert uc.mem_read(data_start, data_end - data_start) == image[offset:offset + data_end - data_start]
            assert uc.mem_read(bss_start, bss_end - bss_start) == bytes(bss_end - bss_start)
        if addr == (sym["s16_preamp_poll"] & ~1):
            reached.append("preamp")
        if addr == (sym["s16_park"] & ~1):
            reached.append("park")

    cpu.hook_add(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, memory_access)
    cpu.hook_add(UC_HOOK_CODE, at_main_or_park)
    cpu.emu_start(HANDOFF | 1 if vector_handoff else entry, APP_LIMIT, count=2000)
    park = sym["s16_park"] & ~1
    assert cpu.reg_read(UC_ARM_REG_PC) in (park, park + 2)
    assert cpu.reg_read(UC_ARM_REG_PRIMASK) == 1
    if reset:
        prefix = (["vector-entry"] if vector_handoff else []) + ["main", "preamp"]
        assert reached[:len(prefix)] == prefix and set(reached[len(prefix):]) == {"park"}
        assert mmio == [(UC_MEM_WRITE, VTOR, 4, APP)]
        assert unpack("<I", cpu.mem_read(sym["s16_identity"], 4)) == (2,)  # NO_TRANSPORT
        assert unpack("<II", cpu.mem_read(sym["s16_monitor_selection"], 8)) == (0, 1)
    else:
        assert reached and set(reached) == {"park"} and not mmio
    return cpu


def check_oca(cpu, sym):
    # The parked image has no physical RX backend. Invoke its packet entry
    # exactly as a transport would, using SRAM for distinct request/reply PDUs.
    scratch = sym["__stack_limit"]
    park = sym["s16_park"] & ~1
    for method, arg, result in ((2, b'\x11', b'\x00'), (1, b'', b'\x03\x11\x00\x13')):
        cmd = pack('>IIIHHB', 17 + len(arg), 0x1020304, 1012, 5, method, len(arg)) + arg
        request = pack('>BHIBH', 0x3b, 1, 9 + len(cmd), 1, 1) + cmd
        cpu.mem_write(scratch, request)
        for reg, value in ((UC_ARM_REG_R0, scratch), (UC_ARM_REG_R1, len(request)),
                           (UC_ARM_REG_R2, scratch + 64), (UC_ARM_REG_R3, 64),
                           (UC_ARM_REG_LR, park | 1)):
            cpu.reg_write(reg, value)
        cpu.emu_start(sym['s16_oca_pdu'], park, count=5000)
        assert cpu.reg_read(UC_ARM_REG_PC) in (park, park + 2) and cpu.reg_read(UC_ARM_REG_SP) == STACK_TOP
        length = cpu.reg_read(UC_ARM_REG_R0)
        expected = pack('>BHIBHIIB', 0x3b, 1, 18 + len(result), 3, 1, 9 + len(result), 0x1020304, 0)
        assert cpu.mem_read(scratch + 64, length) == expected + result


def check_preamp(cpu, sym):
    state = sym["s16_preamp_state"]
    desired_address = sym["__stack_limit"]  # Scratch at the bottom of the emulated stack.
    park = sym["s16_park"] & ~1
    outputs = []

    def observe(uc, _access, addr, size, value, _user):
        if state <= addr < state + 16:
            assert size == 1
            outputs.append((addr - state, value & 0xff))  # Only the stored byte.
        else:
            assert state + 16 <= addr < addr + size <= sym["__bss_end"] or (
                desired_address + 16 <= addr < addr + size <= STACK_TOP), hex(addr)

    cpu.hook_add(UC_HOOK_MEM_WRITE, observe)
    # No core or peripheral MMIO is available to the policy under test.
    cpu.mem_unmap(VTOR & ~0xFFF, 0x1000)
    assert cpu.mem_read(state, 16) == bytes(16)

    def poll(tick, desired, expected):
        outputs.clear()
        cpu.mem_write(desired_address, bytes(desired))
        cpu.reg_write(UC_ARM_REG_R0, state)
        cpu.reg_write(UC_ARM_REG_R1, tick)
        cpu.reg_write(UC_ARM_REG_R2, desired_address)
        cpu.reg_write(UC_ARM_REG_LR, park | 1)
        cpu.emu_start(sym["s16_preamp_poll"], APP_LIMIT, count=2000)
        pc, sp = (cpu.reg_read(reg) for reg in (UC_ARM_REG_PC, UC_ARM_REG_SP))
        # Unicorn can leave PC at WFI or the instruction immediately after it.
        assert pc in (park, park + 2) and sp == STACK_TOP, (hex(pc), hex(sp), outputs)
        assert outputs == expected, (tick, outputs, expected)

    desired = [0x83] * 16
    poll(760, desired, [(ch, 3) for ch in range(16)] + [(0, 0x83)])
    poll(760, desired, [])
    poll(859, desired, [])
    poll(860, desired, [(1, 0x83)])
    desired[:3] = [4, 0x86, 0x85]
    poll(861, desired, [(0, 4), (1, 0x86), (2, 5)])
    poll(1500, desired, [(2, 0x85)])
    poll(1500, desired, [])
    poll(1599, desired, [])
    poll(1600, desired, [(3, 0x83)])
    for ch in range(4, 15):
        poll(1600 + (ch - 3) * 100, desired, [(ch, 0x83)])
    poll(0xffffffce, desired, [(15, 0x83)])
    desired[0] = 0x84
    poll(49, desired, [])
    poll(50, desired, [(0, 0x84)])
    poll(150, desired, [])
    desired[0] = 4
    poll(151, desired, [(0, 4)])
    desired[0] = 0x84
    poll(152, desired, [(0, 0x84)])


if __name__ == "__main__":
    if not __debug__:
        sys.exit("Image validation requires Python assertions; refusing optimized mode")
    image = Path(sys.argv[2]).read_bytes()
    with Path(sys.argv[1]).open("rb") as stream:
        symbols = check_layout(ELFFile(stream), image)
    _, reset_vector, _, hardfault_vector = unpack_from("<4I", image)
    cpu = run_image(image, symbols, reset_vector, vector_handoff=True)
    check_oca(cpu, symbols)
    check_preamp(cpu, symbols)
    run_image(image, symbols, reset_vector, dirty_handoff=True)
    run_image(image, symbols, hardfault_vector, reset=False)
    if len(sys.argv) == 4:
        from intelhex import IntelHex

        record = IntelHex()
        record.frombytes(image, offset=APP)
        record.write_hex_file(sys.argv[3])
    print(f"{len(image)} bytes at {APP:#010x}; vector handoff, dirty entry and default handler checks passed")
    print("Linked preamp policy: SRAM writes matched for 16 channels, 99/100 ticks, late/repeated scans and wrap")
