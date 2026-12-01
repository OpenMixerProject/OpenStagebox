"""Record flattened utilization, external ports, and observable netlist cones."""
from collections import Counter, defaultdict
from hashlib import sha256
import json
from pathlib import Path
import sys


def summarize_ports(netlist):
    ports = netlist['ports']
    cells = netlist['cells']
    drivers = defaultdict(set)
    inputs = defaultdict(set)
    for name, cell in cells.items():
        for port, bits in cell['connections'].items():
            if cell['port_directions'][port] in ('output', 'inout'):
                for bit in bits:
                    if isinstance(bit, int):
                        drivers[bit].add(name)
    for name, port in ports.items():
        if port['direction'] in ('input', 'inout'):
            for bit in port['bits']:
                inputs[bit].add(name)

    def cone(bits):
        visited_bits, visited_cells, upstream = set(), set(), set()
        queue = list(bits)
        while queue:
            bit = queue.pop()
            if bit in visited_bits:
                continue
            visited_bits.add(bit)
            upstream.update(inputs[bit])
            for name in drivers[bit] - visited_cells:
                visited_cells.add(name)
                cell = cells[name]
                queue.extend(b for port, bits in cell['connections'].items()
                             if cell['port_directions'][port] in ('input', 'inout') for b in bits)
        return upstream, visited_cells

    inventory, role_outputs, observable = {}, defaultdict(list), set()
    for name, port in ports.items():
        bits = port['bits']
        item = {'direction': port['direction'], 'width': len(bits)}
        if port['direction'] in ('output', 'inout'):
            upstream, reached = cone(bits)
            observable.update(reached)
            for source in upstream:
                role_outputs[source].append(name)
            item.update(
                constant_bits=[{'index_from_lsb': i, 'value': b}
                               for i, b in enumerate(bits) if not isinstance(b, int)],
                input_ports=sorted(upstream),
                cone_cells_by_type=dict(Counter(cells[c]['type'] for c in reached)),
            )
        inventory[name] = item
    for name in ports:
        if ports[name]['direction'] in ('input', 'inout'):
            inventory[name]['reaches_outputs'] = sorted(role_outputs[name])

    return inventory, {
        'retained_hard_blocks': [{'name': name, 'type': cell['type'], 'observable': name in observable}
                                 for name, cell in sorted(cells.items())
                                 if cell['type'].startswith(('RAMB16', 'MULT18X18'))],
        'nonobservable_cells_by_type': dict(Counter(cell['type'] for name, cell in cells.items()
                                                   if name not in observable)),
    }


def check_active_board(top, ports, instances, resources, observability, mapped):
    wrapper = top == 's16_p0aja_top'
    core = next(name for name in instances if name.startswith('s16_p0aja_core'))
    for name in ('s16_ethernet_bridge', 'aes67_top', 's16_board_control', 's16_converter_tdm', 's16_aes67_pcm'):
        assert sum(n for kind, n in instances[core].items() if kind.startswith(name + '_')) == 1, name
    if Path('source/rtl/s16_packet_wire.vhd').exists():
        assert sum(n for kind, n in instances[core].items() if kind.startswith('s16_packet_wire_')) == 1
        assert sum(n for kind, n in instances[core].items() if kind.startswith('s16_sfd_time_')) == 3
        mailbox = [b for b in observability['retained_hard_blocks'] if 'packet_wire.' in b['name']]
        assert len(mailbox) == 2 and all(b['type'] == 'RAMB16_S9_S9' and b['observable'] for b in mailbox)

    adc = 'ad_data' if wrapper else 'adc_data'
    dac = 'da_data0' if wrapper else 'dac_data'
    control = ['mcu_pa6_io'] if wrapper else ['mcu_pa6_o', 'mcu_pa6_oe_o']
    mcu = {'mcu_pa5_i', 'mcu_pa7_i', 'mcu_pc0_i', 'mcu_pc1_i'}
    # The clock probe and live audio profiles are mutually exclusive.
    pll_idle = {'pll_ref_o': '0', 'pll_sck_o': '0', 'pll_din_o': '0', 'pll_cs_n_o': '1'}
    assert {p for p in ports if ports[p]['direction'] == 'input' and not ports[p]['reaches_outputs']} == {'pll_return_i'}
    assert not any(p.get('constant_bits') for name, p in ports.items() if name not in pll_idle)
    assert {adc, 'b_rxd'} <= set(ports['a_txd']['input_ports'])
    assert {adc, 'a_rxd'} <= set(ports['b_txd']['input_ports'])
    assert {'a_rxd', 'b_rxd', 'mcu_pa5_i'} <= set(ports[dac]['input_ports']), dac
    assert all(mcu <= set(ports[out]['input_ports']) for out in control)
    bridge_ram = [b for b in observability['retained_hard_blocks'] if 'bridge.ingress_' in b['name']]
    assert len(bridge_ram) == 12 and all(b['type'] == 'RAMB16_S4_S4' for b in bridge_ram)
    assert observability['nonobservable_cells_by_type'] == ({'IBUF': 1} if wrapper else {})
    assert resources['dedicated_multipliers'] > 0 and resources['block_rams'] > len(bridge_ram)
    if wrapper:
        cells = resources['primitive_counts']
        assert cells['bufg_Bstub'] == cells['oddr2_Bstub'] == 2
        assert all(sum(n for c, n in cells.items() if c.startswith(f'dcm_sp_Bstub_25_{divide}_')) == 1
                   for divide in (4, 8))
        assert cells['IOBUF'] == 1 and cells['OBUFT'] == 11
        buffers = {c['connections']['O'][0]: c['connections'] for c in mapped['cells'].values() if c['type'] == 'OBUFT'}
        pads = {p: buffers[v['bits'][0]] for p, v in mapped['ports'].items() if v['bits'][0] in buffers}
        for name in pll_idle:
            assert pads[name]['T'] == ['1'], name
        assert isinstance(pads[dac]['T'][0], int)
        for name in ('ad_mclk', 'ad_bclk', 'ad_fsync', 'da_mclk', 'da_bclk', 'da_fsync', dac):
            assert pads[name]['T'] == pads[dac]['T'], name
            assert isinstance(pads[name]['I'][0], int), name
    else:
        for name, value in pll_idle.items():
            assert mapped['ports'][name]['bits'] == [value], name
    return 'passed'


def main(top):
    mapped = json.loads(Path('mapped.json').read_text())['modules'][top]
    stat = json.loads(Path('elaborated.stat.json').read_text())
    actual = Counter(cell['type'] for cell in mapped['cells'].values())
    extra = {kind for kind in actual if kind in ('IBUF', 'OBUF', 'OBUFT', 'IOBUF', 'bufg_Bstub', 'oddr2_Bstub')
             or kind.startswith('dcm_sp_Bstub_')}
    mapped_stat = json.loads(Path('mapped.stat.json').read_text())['modules']['\\' + top]
    mapped_use = {'primitive_counts': mapped_stat['num_cells_by_type'],
                  'top_port_bits': mapped_stat['num_port_bits']}
    for name, prefix in (('lut_cells', 'LUT'), ('flip_flops', 'FD'),
                         ('block_rams', 'RAMB16'), ('dedicated_multipliers', 'MULT18X18')):
        mapped_use[name] = sum(n for kind, n in actual.items() if kind.startswith(prefix))
    assert actual == mapped_use['primitive_counts'], (actual, mapped_use)
    ports, observability = summarize_ports(mapped)
    assert sum(p['width'] for p in ports.values()) == mapped_use['top_port_bits']
    elaborated = {name.lstrip('\\'): {cell: count for cell, count in data['num_cells_by_type'].items()
                                    if '\\' + cell in stat['modules'] or cell in extra}
                  for name, data in stat['modules'].items()}
    capacities = {'lut_cells': 11264, 'flip_flops': 11264, 'block_rams': 32,
                  'dedicated_multipliers': 32}
    generics = Path('generics.txt').read_text().split()
    result = {
        'top': top,
        'target': 'XC3S1400A',
        'scope': 'flattened pin-free mapped primitives; no packing, pad assignments, placement, or timing',
        'flags': Path('flags.txt').read_text().strip(),
        'tools': Path('tools.txt').read_text().splitlines(),
        'upstream_revisions': Path('upstream-revisions.txt').read_text().splitlines(),
        'generics': generics,
        'inputs_sha256': dict((path, digest) for digest, path in
                              (line.split(maxsplit=1) for line in Path('local-inputs.sha256').read_text().splitlines())),
        'analyzed_manifest_sha256': sha256(Path('analyzed-inputs.sha256').read_bytes()).hexdigest(),
        'generated_verilog_sha256': sha256(Path('design.v').read_bytes()).hexdigest(),
        'elaborated_instances': {name: children for name, children in elaborated.items() if children},
        'resources': mapped_use,
        'device_capacity': capacities,
        'nominal_remaining': {name: n - mapped_use[name] for name, n in capacities.items()},
        'output_cones': 'Conservative structural reachability; includes clocks/control and all input pins of multi-output cells.',
        'ports': ports,
        **observability,
    }
    active = ['-gENABLE_MCU_WIRE=true', '-gENABLE_UNDISCIPLINED_AUDIO=true']
    if top == 's16_p0aja_top':
        active += ['-gENABLE_RMII_PADS=true', '-gENABLE_CONVERTER_PADS=true']
    if top in ('s16_p0aja_core', 's16_p0aja_top') and set(active) <= set(generics):
        result['active_board_retention_checks'] = check_active_board(top, ports, elaborated, mapped_use, observability, mapped)
    if top == 's16_p0aja_top' and '-gENABLE_MCU_WIRE=false' in generics:
        pa6 = mapped['ports']['mcu_pa6_io']['bits']
        buffers = [c['connections'] for c in mapped['cells'].values()
                   if c['type'] == 'IOBUF' and c['connections']['IO'] == pa6]
        assert len(buffers) == 1 and buffers[0]['T'] == ['1']
        assert not any(ports[name]['reaches_outputs'] for name in ('mcu_pa5_i', 'mcu_pa7_i', 'mcu_pc0_i', 'mcu_pc1_i'))
        assert not any('s16_packet_wire_' in kind or 's16_sfd_time_' in kind
                       for children in elaborated.values() for kind in children)
        result['disabled_mcu_checks'] = 'passed: PA6 always high-Z, no observable MCU input or mailbox instances'
    print(json.dumps(result, indent=2, sort_keys=True))


if __name__ == '__main__':
    main(*sys.argv[1:])
