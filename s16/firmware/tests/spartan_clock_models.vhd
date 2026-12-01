-- Functional clock models for the board-port test only. Not UNISIM timing.
library ieee;
use ieee.std_logic_1164.all;
entity DCM_SP is
    generic (CLKFX_MULTIPLY : integer := 4; CLKFX_DIVIDE : integer := 1;
             CLKIN_PERIOD : real := 0.0; CLK_FEEDBACK : string := "NONE");
    port (CLKIN, CLKFB, RST, DSSEN, PSCLK, PSEN, PSINCDEC : in std_logic;
          CLKFX, LOCKED : out std_logic);
end entity;
architecture model of DCM_SP is
    constant half_period : time := 1 ns * CLKIN_PERIOD * CLKFX_DIVIDE / (2*CLKFX_MULTIPLY);
    signal tick : std_logic := '0';
begin
    tick <= not tick after half_period;
    CLKFX <= tick when RST = '0' else '0';
    process
    begin
        LOCKED <= '0';
        wait until RST = '0';
        for i in 1 to 8 loop wait until rising_edge(CLKIN); end loop;
        loop
            LOCKED <= '1';
            wait until rising_edge(CLKIN) or RST = '1' for 100 ns;
            exit when not (rising_edge(CLKIN) and RST = '0');
        end loop;
        LOCKED <= '0';
        wait until rising_edge(CLKIN);
        for i in 1 to 8 loop wait until rising_edge(CLKIN); end loop;
        LOCKED <= '1';
        wait;
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
entity BUFG is
    port (I : in std_logic; O : out std_logic);
end entity;
architecture model of BUFG is begin O <= I; end architecture;

library ieee;
use ieee.std_logic_1164.all;
entity ODDR2 is
    port (C0, C1, CE, D0, D1, R, S : in std_logic; Q : out std_logic);
end entity;
architecture model of ODDR2 is
begin
    process(C0,C1,R,S)
    begin
        if R = '1' then Q <= '0';
        elsif S = '1' then Q <= '1';
        elsif C0'event and C0 = '1' and CE = '1' then Q <= D0;
        elsif C1'event and C1 = '1' and CE = '1' then Q <= D1;
        end if;
    end process;
end architecture;
