-- GHDL declarations only. Yosys resolves these names to the Xilinx primitives;
-- these are not simulation models, timing arcs, pad assignments, or a UCF.
library ieee;
use ieee.std_logic_1164.all;
entity DCM_SP is
    generic (CLKFX_MULTIPLY : integer := 4; CLKFX_DIVIDE : integer := 1;
             CLKIN_PERIOD : real := 0.0; CLK_FEEDBACK : string := "NONE");
    port (CLKIN, CLKFB, RST, DSSEN, PSCLK, PSEN, PSINCDEC : in std_logic;
          CLKFX, LOCKED : out std_logic);
    attribute syn_black_box : boolean;
    attribute syn_black_box of DCM_SP : entity is true;
end entity;
architecture stub of DCM_SP is begin end architecture;

library ieee;
use ieee.std_logic_1164.all;
entity BUFG is
    port (I : in std_logic; O : out std_logic);
    attribute syn_black_box : boolean;
    attribute syn_black_box of BUFG : entity is true;
end entity;
architecture stub of BUFG is begin end architecture;

library ieee;
use ieee.std_logic_1164.all;
entity ODDR2 is
    port (C0, C1, CE, D0, D1, R, S : in std_logic; Q : out std_logic);
    attribute syn_black_box : boolean;
    attribute syn_black_box of ODDR2 : entity is true;
end entity;
architecture stub of ODDR2 is begin end architecture;
