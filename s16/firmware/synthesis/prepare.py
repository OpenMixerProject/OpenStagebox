"""Lower the pinned aes67_top's PHC record to single-direction ports.

Operate only on the scratch snapshot. Same members, types and drivers; no
second clock model. Adapt the existing top bench's port map in that snapshot.
"""
from pathlib import Path


fields = (
    ('wallclock_seconds_o', 'out', 'unsigned(47 downto 0)'),
    ('wallclock_nanoseconds_o', 'out', 'unsigned(29 downto 0)'),
    ('wallclock_set_i', 'in', 'std_logic'),
    ('wallclock_do_phasejump_i', 'in', 'std_logic'),
    ('wallclock_seconds_i', 'in', 'std_logic_vector(47 downto 0)'),
    ('wallclock_nanoseconds_i', 'in', 'std_logic_vector(29 downto 0)'),
    ('freq_correction_ppb_i', 'in', 'signed(19 downto 0)'),
    ('nco_ppb_adj_i', 'in', 'signed(47 downto 0)'),
    ('nco_ppb_adj_valid_i', 'in', 'std_logic'),
)


def change(path, replacements):
    path = Path(path)
    text = path.read_text()
    for before, after in replacements:
        if text.count(before) != 1:
            raise SystemExit(f'{path}: expected one occurrence of {before!r}')
        text = text.replace(before, after)
    path.write_text(text)


def bindings(actual):
    return ',\n        '.join(f'{name} => {actual}{name}' for name, _, _ in fields)


ports = '\n        '.join(f'{name} : {direction} {kind};'
                          for name, direction, kind in fields)
change('FPGA/aes67_top.vhd', (
    ('use work.system_cfg_pkg.all;', 'use work.system_cfg_pkg.all;\nuse work.s16_endpoint_profile.all;'),
    ('syscfg : t_global_system_cfg := global_system_cfg_cyc',
     'software_ptp : boolean := true;\n        syscfg : t_global_system_cfg := endpoint_config(software_ptp)'),
    ('wallclock_signals : INOUT t_wallclock_signals;', ports),
    ('wallclock_signals_io => wallclock_signals', bindings('')),
))

assign = '\n'.join(f'    {name} <= wallclock_signals.{name};' if direction == 'out'
                   else f'    wallclock_signals.{name} <= {name};'
                   for name, direction, _ in fields)
start = '\t-- wallclock_signals is a mixed-direction record.'
end = '\n\ttimestamps_o <= eth_timestamps;'
ptp = Path('FPGA/ptp/ptp_module.vhd')
old = ptp.read_text()
change(ptp, (
    ('wallclock_signals_io : INOUT t_wallclock_signals;', ports),
    (old[old.index(start):old.index(end)], assign + '\n'),
    ('wallclock_signals => wallclock_signals', bindings('wallclock_signals.')),
))

wallclock = Path('FPGA/ptp/wallclock.vhd')
# The leaf no longer reads its INs via the tristate record or writes OUTs into it.
change(wallclock, (
    ('wallclock_signals : inout t_wallclock_signals := WALLCLOCK_SIGNALS_UNDRIVEN;', ports),
))
text = wallclock.read_text()
wallclock.write_text(text.replace('wallclock_signals.', ''))

# Profile has management disabled; preserve the public pin shape but remove
# the unused child connection, which would otherwise lower a hierarchy of Z.
change('FPGA/ethernet_top.vhd', (('mdio_io => enet_mdio', 'mdio_io => open'),))
change('tb_s16_aes67_top.vhd', (('wallclock_signals => wallclock', bindings('wallclock.')),))
