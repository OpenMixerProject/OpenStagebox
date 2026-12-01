"""Check the board ABI and sheet candidates; guard an offline RMII-only route."""
import csv
import hashlib
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent


def inventory(rtl):
    ports = re.search(r'\bport\s*\((.*?)\);\s*end entity', rtl, re.S)[1]
    declared = {}
    for decl in ports.split(';'):
        names, direction, vector, msb = re.fullmatch(
            r"\s*([\w,\s]+):\s*(inout|in|out)\s+std_logic(_vector\((\d+) downto 0\))?(?:\s*:=\s*'[01]')?\s*",
            decl).groups()
        declared.update((name.strip(), (direction, 1 if not vector else int(msb) + 1)) for name in names.split(','))
    rows = {r['port']: r for r in csv.DictReader((HERE / 'p0aja-ports.tsv').open(), delimiter='\t')}
    expected = {name if n == 1 else f'{name}<{i}>': direction
                for name, (direction, n) in declared.items() for i in range(n)}
    if {name: r['direction'] for name, r in rows.items()} != expected:
        raise ValueError('top ABI changed: revise the per-bit audit')
    ds = {r['ball']: r for r in csv.DictReader((HERE / 'vendor_pins.csv').open()) if r['package'] == 'FT256'}
    stock = {r['balls_by_package']['ft256']: r for r in json.loads((HERE / 'die-evidence.json').read_text())['active_die_io'].values()}
    balls = set()
    for row in rows.values():
        ball = row['ball']
        if ball == '-':
            continue
        if ball in balls or not ds[ball]['vendor_pin'].startswith('IO_') or ball not in stock:
            raise ValueError(f'{ball}: duplicate/non-user/inactive stock ball')
        balls.add(ball)
        direction = {'in': 'input', 'out': 'output', 'inout': 'inout'}[row['direction']]
        # Stock drives the post-configuration MISO reply. The replacement
        # exposes a tristate pad so it can relinquish the shared flash SO net.
        if (row['port'], ball, direction) == ('mcu_pa6_io', 'T14', 'inout'):
            direction = 'output'
        if stock[ball]['direction'] != direction and not (direction == 'input' and ball in {'D14', 'M15'} and stock[ball]['direction'] == 'inout'):
            raise ValueError(f'{ball}: stock direction conflicts: {stock[ball]["direction"]}')
        row.update(bank=ds[ball]['vendor_bank_or_group'], stock_site=stock[ball]['iob_tile'],
                   vendor_pin=ds[ball]['vendor_pin'], stock_direction=stock[ball]['direction'])
    uart = stock[rows['ad_tx_o']['ball']]
    route = uart['ioi_selected_inputs']['O1']
    if (uart['ioi']['MUX_O'] != 'O1' or route['pin_inverted'] or
            set(route['route_roots']) != {stock[rows['mcu_pa2_i']['ball']]['input_wires']['I']}):
        raise ValueError('card TX does not match the stock non-inverting UART route')
    reset = stock[rows['ad_reset_n_o']['ball']]['ioi']
    if (reset['MUX_O'], reset['FFO_INIT']) != ('FFO1', '0'):
        raise ValueError('card reset does not match the stock initially-low register')
    return declared, rows


def wrapper(declared, rows, profile='rmii-only'):
    groups = {'rmii-only': {'clock'}, 'clock-probe-only': {'clock', 'mcu', 'cs2000'},
              'preamp-only': {'clock', 'mcu', 'preamp'}}[profile]
    kept = {name.split('<')[0] for name, r in rows.items()
            if r['group'] in groups or r['group'].startswith('rmii_')}
    decls, bindings = [], []
    for name, (direction, width) in declared.items():
        if name in kept:
            size = f' [{width - 1}:0]' if width > 1 else ''
            verilog_dir = {'in': 'input', 'out': 'output', 'inout': 'inout'}[direction]
            decls.append(f'{verilog_dir}{size} {name}')
        value = name if name in kept else f"{width}'b0" if direction == 'in' else ''
        bindings.append(f'.{name}({value})')
    return f'\nmodule p0aja_{profile.replace("-", "_")}(\n  ' + ',\n  '.join(decls) + '\n);\n  s16_p0aja_top board(\n    ' + ',\n    '.join(bindings) + '\n  );\nendmodule\n'


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def gate(rows, ucf, review, design):
    record = json.loads(Path(review).read_text())
    required = ('fitted_revision', 'oscillator', 'bank_voltages', 'phy_straps_and_reset',
                'rmii_setup_hold_and_drive', 'clock_and_cdc_review')
    if record.get('profile') != 'rmii-only' or any(not isinstance(record.get(k), str) or not record[k].strip() for k in required):
        raise ValueError('missing fitted-board review evidence')
    if record.get('ucf_sha256') != digest(ucf) or record.get('bound_design_sha256') != digest(design):
        raise ValueError('review does not match UCF and bound design hashes')
    statements = [s.strip() for s in re.sub(r'#.*', '', Path(ucf).read_text()).split(';') if s.strip()]
    physical = {name: r for name, r in rows.items() if r['group'] == 'clock' or r['group'].startswith('rmii_')}
    assignments = {}
    for s in statements:
        if re.search(r'\b(?:TIG|CLOCK_DEDICATED_ROUTE|ALLOW_UNMATCHED_LOC)\b', s, re.I):
            raise ValueError(f'timing/placement bypass prohibited: {s}')
        if m := re.match(r'^NET\s+"([^"]+)"\s+(LOC|IOSTANDARD)\s*=\s*"?([\w]+)"?$', s, re.I):
            port, attr, value = m[1], m[2].upper(), m[3].upper()
            if port not in physical or (port, attr) in assignments:
                raise ValueError(f'excluded or duplicate pin assignment: {s}')
            assignments[port, attr] = value
        elif re.search(r'\b(?:LOC|IOSTANDARD)\s*=', s, re.I):
            raise ValueError(f'use standalone audited LOC/IOSTANDARD statements: {s}')
    for port, row in physical.items():
        if assignments.get((port, 'LOC')) != row['ball'] or assignments.get((port, 'IOSTANDARD'), 'DEFAULT') == 'DEFAULT':
            raise ValueError(f'{port}: expected audited LOC and explicit IOSTANDARD')
        if row['group'] in ('rmii_rx', 'rmii_tx'):
            direction = 'IN' if row['group'] == 'rmii_rx' else 'OUT'
            prefix = rf'NET\s+"{re.escape(port)}"\s+OFFSET\s*=\s*{direction}\b'
            if not any(re.match(prefix, s, re.I) for s in statements):
                raise ValueError(f'{port}: missing explicit OFFSET {direction}')
    groups = [m[1] for s in statements if (m := re.fullmatch(r'NET\s+"fpgaclk"\s+TNM_NET\s*=\s*"?([\w]+)"?', s, re.I))]
    if len(groups) != 1 or not any(re.match(rf'TIMESPEC\s+"?\w+"?\s*=\s*PERIOD\s+"?{re.escape(groups[0])}"?(?=\s)', s, re.I)
                                   for s in statements):
        raise ValueError('missing fpgaclk TNM_NET/PERIOD; review generated clocks separately')


if __name__ == '__main__':
    action, top, *args = sys.argv[1:]
    declared, rows = inventory(Path(top).read_text())
    if action == 'inventory':
        print(json.dumps(rows, indent=2))
    elif action == 'wrapper':
        print(wrapper(declared, rows, *args), end='')
    elif action == 'template':
        print('# P0AJA sheet candidates. Comments only; NOT for NGDBuild.')
        for port, row in rows.items():
            print(f'# {port} [{row["group"]}]: {row["pending"]}')
            if row['group'] == 'clock' or row['group'].startswith('rmii_'):
                print(f'# NET "{port}" LOC = "{row["ball"]}";')
                print(f'# NET "{port}" IOSTANDARD = <verified-standard>;')
        print('# Add measured fpgaclk PERIOD and reviewed per-pin RMII OFFSET IN/OUT.')
    elif action == 'gate':
        gate(rows, *args)
    else:
        raise SystemExit(f'unknown action: {action}')
