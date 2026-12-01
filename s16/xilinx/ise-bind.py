"""Adapt the GHDL Verilog export for XST and bind its Spartan primitives."""
from pathlib import Path
import re
import sys


def lower_constant_drivers(module):
    # XST rejects an implicit sensitivity list with no signals. GHDL emits
    # this form for initialized signals whose only driver is the same constant.
    pattern = (r"^  always @\*\n    (?P<name>\w+) = (?P<value>\d+'b[01xz]+); // \(isignal\)\n"
               r"  initial\n    (?P=name) = (?P=value);$")
    for match in list(re.finditer(pattern, module, re.M)):
        name, value = match.group('name', 'value')
        module, count = re.subn(rf'^  reg( \[\d+:\d+\])? {name};$',
                                rf'  wire\1 {name};', module, flags=re.M)
        if count != 1:
            raise ValueError(f'{name}: expected one declaration for constant driver')
        module = module.replace(match[0], f'  assign {name} = {value};', 1)
    return module


def lower_packed_muxes(module):
    # XST rejects the generated packed indexed slices in several modules.
    # Use the same table of fixed-width arms, with X for an unknown selector.
    widths = {name: int(msb) + 1 if msb else 1 for msb, name in
              re.findall(r'^  (?:wire|reg)(?: \[(\d+):0\])? (\w+);$', module, re.M)}
    pattern = r'^  assign (\w+) = (\w+)\[(\w+) \* ([1-9]\d*) \+: \4\]; //\(Bmux\)$'
    for match in list(re.finditer(pattern, module, re.M)):
        out, data, sel, width = match.groups()
        width = int(width)
        bits = widths[sel]
        if widths[out] != width or widths[data] != (width << bits):
            raise ValueError(f'{out}: unexpected packed mux shape')
        lines = ['  always @*', f'    case ({sel})']
        for i in range(1 << bits):
            start = i * width
            part = str(start) if width == 1 else f'{start + width - 1}:{start}'
            lines.append(f"      {bits}'d{i}: {out} = {data}[{part}];")
        lines += [f"      default: {out} = {width}'bx;", '    endcase']
        module, count = re.subn(rf'^  wire( \[\d+:0\])? {out};$', rf'  reg\1 {out};', module, flags=re.M)
        if count != 1:
            raise ValueError(f'{out}: expected one wire declaration for mux output')
        module = module.replace(match[0], '\n'.join(lines), 1)
    return module


def bind(design, rtl):
    pins = 'CLKIN CLKFB RST DSSEN PSCLK PSEN PSINCDEC CLKFX LOCKED'
    specs = {
        'system_dcm': ('dcm_sp_Bstub_25_4_[0-9a-f]+', 'DCM_SP', pins, 4),
        'phy_dcm': ('dcm_sp_Bstub_25_8_[0-9a-f]+', 'DCM_SP', pins, 8),
        'sys_buf': ('bufg_Bstub', 'BUFG', 'I O', None),
        'ref_buf': ('bufg_Bstub', 'BUFG', 'I O', None),
        'port_a_clock': ('oddr2_Bstub', 'ODDR2', 'C0 C1 CE D0 D1 R S Q', None),
        'port_b_clock': ('oddr2_Bstub', 'ODDR2', 'C0 C1 CE D0 D1 R S Q', None),
    }
    for label, (stub, primitive, ports, divide) in specs.items():
        params = ''
        if divide is not None:
            # The GHDL module suffix hashes the real-valued generic. Cross-check
            # the actual RTL before restoring it, rather than guessing from the hash.
            if not re.search(rf'{label}\s*:\s*DCM_SP\s+generic map\s*'
                             rf'\(25,\s*{divide},\s*62\.5,\s*"NONE"\)', rtl):
                raise ValueError(f'{label}: revise binding for changed DCM generics')
            params = (f' #(.CLKFX_MULTIPLY(25), .CLKFX_DIVIDE({divide}), '
                      '.CLKIN_PERIOD(62.5), .CLK_FEEDBACK("NONE"))')
        pattern = rf'\b{stub}\s+{label}\s*\((.*?)\);'
        matches = list(re.finditer(pattern, design, re.S))
        if len(matches) != 1:
            raise ValueError(f'{label}: expected exactly one generated primitive instance')
        ports = ports.split()
        body = matches[0][1]
        if re.findall(r'\.(\w+)\(', body) != [p.lower() for p in ports]:
            raise ValueError(f'{label}: generated port associations changed')
        body = re.sub(r'\.(\w+)\(', lambda m: '.' + m[1].upper() + '(', body)
        design = design[:matches[0].start()] + f'{primitive}{params} {label} ({body});' + design[matches[0].end():]
    design, removed = re.subn(r"\(\* syn_black_box=1'b1 \*\) module "
                             r'(?:dcm_sp|bufg|oddr2)_Bstub\w*\b.*?\bendmodule\n', '', design, flags=re.S)
    if removed != 4 or re.search(r'(?:dcm_sp|bufg|oddr2)_Bstub', design, re.I):
        raise ValueError('unexpected primitive declarations or unbound stubs')
    return re.sub(r'^module\b.*?^endmodule\b', lambda m: lower_packed_muxes(lower_constant_drivers(m[0])),
                  design, flags=re.M | re.S)


if __name__ == '__main__':
    design, rtl = map(Path, sys.argv[1:])
    def zero_ram(match):
        # XST spends minutes elaborating each unrolled 8192-word initializer.
        # Substitute only a complete descending sequence of identical zeros.
        decl, name, high, body, width = match.groups()
        depth = int(high) + 1
        if depth < 256:
            return match[0]
        value = '0' * int(width)
        if body != ''.join(f"    {name}[{i}] = {width}'b{value};\n" for i in reversed(range(depth))):
            return match[0]
        path = Path(f'zeros_{depth}_{width}.mem')
        path.write_text((value + '\n') * depth)
        return decl + f'  initial $readmemb("{path}", {name}, 0, {high});'

    memory = (r'(  reg \[\d+:0\] (\w+)\[(\d+):0\] ; // memory\n)  initial begin\n'
              r"(    \2\[\d+\] = (\d+)'b0+;\n(?:    \2\[\d+\] = \d+'b0+;\n)*)    end")
    print(re.sub(memory, zero_ram, bind(design.read_text(), rtl.read_text())), end='')
