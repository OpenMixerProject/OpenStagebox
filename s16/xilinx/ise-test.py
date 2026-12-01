"""Exercise the preflight on prepared directories; never execute ISE."""
import json
from pathlib import Path
from runpy import run_path
import subprocess
import sys
from tempfile import TemporaryDirectory

here = Path(__file__).resolve().parent
audit = run_path(str(here / 'ise-audit.py'))
bind = run_path(str(here / 'ise-bind.py'))['bind']
build = Path(sys.argv[1])
original = (build / 'export/source/rtl/s16_p0aja_top.vhd').read_text()
declared, rows = audit['inventory'](original)
assert {n: r['ball'] for n, r in rows.items() if r['group'] == 'mcu'} == {
    'mcu_pa5_i': 'R14', 'mcu_pa7_i': 'P10', 'mcu_pa6_io': 'T14', 'mcu_pc0_i': 'R5', 'mcu_pc1_i': 'T4'}
profile = (build / 'profile.txt').read_text().strip()
wrapper = audit['wrapper'](declared, rows, profile)
assert (build / 'bound.v').read_text().endswith(wrapper)
ports = wrapper.split(');', 1)[0]
probe = profile == 'clock-probe-only'
cards = profile == 'preamp-only'
card_ports = {'mcu_pa2_i': 'P11', 'ad_tx_o': 'C6', 'ad_reset_n_o': 'C7'}
assert {n: r['ball'] for n, r in rows.items() if r['group'] == 'preamp'} == card_ports
assert not any(name.startswith('hp_') for name in declared)
assert all((name in ports) == cards for name in card_ports)
assert not any(name in ports for name in declared if name not in card_ports and name.startswith(('ad_', 'da_')))
assert all(n.split('<')[0] in ports for n, r in rows.items() if r['group'].startswith('rmii_'))
assert {n for n in declared if n.startswith('pll_') and n in ports} == (
    {'pll_return_i', 'pll_ref_o', 'pll_cs_n_o', 'pll_sck_o', 'pll_din_o'} if probe else set())
assert ('inout mcu_pa6_io' in ports) == (probe or cards)
assert set((build / 'export/generics.txt').read_text().splitlines()) == {
    '-gENABLE_RMII_PADS=true', '-gENABLE_CONVERTER_PADS=false', '-gENABLE_UNDISCIPLINED_AUDIO=false',
    f'-gENABLE_PREAMP_CARD_PADS={str(cards).lower()}', f'-gENABLE_CS2000_PROBE={str(probe).lower()}',
    f'-gENABLE_MCU_WIRE={str(probe or cards).lower()}'}
assert all(line.startswith('#') for line in (build / 'candidates.ucf.txt').read_text().splitlines())
if probe or cards:
    for stage in ('translate', 'map', 'par', 'trace'):
        rejected = subprocess.run(['bash', here / 'ise-build.sh', stage, build, 'absent.ucf', 'absent.json'],
                                  capture_output=True, text=True)
        assert rejected.returncode == 2 and 'profile is synthesis-only' in rejected.stderr, rejected
    # Check the actual optimized export, not just its top-level pin names.
    top = 'p0aja_' + profile.replace('-', '_')
    paths = ([('i:pll_return_i', '%co*', 'w:board.logic.probe_measured'),
              ('w:mcu_pa6_io', '%ci*', 'w:board.logic.probe_measured')] if probe else
             [('i:mcu_pa2_i', '%co*', 'w:ad_tx_o'), ('w:ad_reset_n_o', '%ci*', 'w:board.logic.reset_n'),
              ('w:ad_tx_o', '%ci*', 'w:board.logic.reset_n')])
    if cards:
        paths.extend([(f'i:{port}_rxd', '%co*', 'w:board.logic.pkt_rx_data') for port in ('a', 'b')])
        paths.extend([(f'w:{port}_txd', '%ci*', 'w:board.logic.pkt_tx_data') for port in ('a', 'b')])
        paths.append(('w:mcu_pa6_io', '%ci*', 'w:board.logic.pkt_rx_data'))
    check_paths = ''.join(f'select -assert-count 1 {top}/{src} {cone} %a {top}/{dst} %i; ' for src, cone, dst in paths)
    with TemporaryDirectory() as temp:
        netlist = Path(temp) / 'opt.json'
        subprocess.run(['yosys', '-Q', '-T', '-q', '-p',
                        'read_verilog -lib +/xilinx/cells_sim.v +/xilinx/cells_xtra.v; '
                        f'read_verilog -noautowire bound.v; hierarchy -check -top {top}; '
                        'proc; check -assert; flatten; opt; memory_collect; '
                        + check_paths +
                        f'select {top}; write_json -selected "{netlist}"'], cwd=build, check=True)
        nets = json.loads(netlist.read_text())['modules'][top]['netnames']
        for signal in ('profile_ready', 'permit', 'armed'):
            assert nets['board.logic.' + signal]['bits'] == ['0'], signal
        for name, (direction, _) in declared.items():
            if direction == 'out' and name.startswith(('ad_', 'da_')) and not (cards and name in card_ports):
                assert nets['board.' + name]['bits'] == ['z'], name

with TemporaryDirectory() as temp:
    ucf, review = Path(temp) / 'fixture.ucf', Path(temp) / 'fixture.json'
    design = build / 'bound.v'
    fields = 'fitted_revision oscillator bank_voltages phy_straps_and_reset rmii_setup_hold_and_drive clock_and_cdc_review'
    record = {**dict.fromkeys(fields.split(), 'UNIT TEST ONLY'), 'profile': 'rmii-only',
              'bound_design_sha256': audit['digest'](design)}
    # Deliberately not ISE syntax/values; these are lexer test inputs only.
    lines = ['NET "fpgaclk" TNM_NET = ROOT;', 'TIMESPEC TS_ROOT = PERIOD ROOT TEST_FIXTURE;']
    for port, row in rows.items():
        group = row['group']
        if group != 'clock' and not group.startswith('rmii_'):
            continue
        lines += [f'NET "{port}" LOC = "{row["ball"]}";', f'NET "{port}" IOSTANDARD = TEST_FIXTURE;']
        if group in ('rmii_rx', 'rmii_tx'):
            lines.append(f'NET "{port}" OFFSET = {"IN" if group == "rmii_rx" else "OUT"} TEST_FIXTURE;')
    good = '\n'.join(lines)

    def check(text, expected=None, **override):
        ucf.write_text(text)
        review.write_text(json.dumps({**record, 'ucf_sha256': audit['digest'](ucf), **override}))
        try:
            audit['gate'](rows, ucf, review, design)
        except ValueError as exc:
            assert expected and expected in str(exc), str(exc)
        else:
            assert expected is None, expected

    check(good)
    check((build / 'candidates.ucf.txt').read_text(), 'expected audited LOC')
    check(good, 'hashes', ucf_sha256='stale')
    check(good, 'evidence', oscillator='')
    check(good.replace('"T8"', '"D6"'), 'audited LOC')
    check(good.replace('PERIOD ROOT', 'PERIOD OTHER'), 'TNM_NET/PERIOD')
    check(good.replace('NET "a_rx_er" OFFSET = IN TEST_FIXTURE;', ''), 'OFFSET IN')
    check(good + '\nNET "mcu_pa6_io" LOC = "T14";', 'excluded')
    check(good + '\nNET "pll_return_i" LOC = "R9";', 'excluded')
    for port, ball in card_ports.items():
        check(good + f'\nNET "{port}" LOC = "{ball}";', 'excluded')
    check(good + '\nNET "*" TIG;', 'bypass prohibited')

try:
    bind((build / 'export/design.v').read_text(), original.replace('25, 4, 62.5', '25, 4, 60.0'))
except ValueError as exc:
    assert 'changed DCM generics' in str(exc)
else:
    raise AssertionError('changed DCM generic unexpectedly accepted')
print(f'{profile}: wrapper, generics, comment-only template and preflight guard cases passed.')
