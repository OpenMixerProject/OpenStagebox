library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- REF_CLK toggles once per physical SFD. Timestamp in the PHC domain and
-- return the registered seconds/ns as one held bundle, not independent CDCs.
entity s16_sfd_time is
    port (sys_clk, sys_reset_n, ref_clk, ref_reset_n, sfd_toggle : in std_logic;
          phc_sec : in unsigned(47 downto 0); phc_ns : in unsigned(29 downto 0);
          stamp : out std_logic_vector(78 downto 0));
end entity;

architecture rtl of s16_sfd_time is
    signal event_sync, return_sync : std_logic_vector(1 downto 0);
    signal seen, returned : std_logic;
    signal timestamp, ref_timestamp : std_logic_vector(77 downto 0);
    signal have_timestamp : std_logic;
    attribute ASYNC_REG : string;
    attribute ASYNC_REG of event_sync, return_sync : signal is "TRUE";
begin
    stamp <= (have_timestamp and (returned xnor sfd_toggle)) & ref_timestamp;
    process(sys_clk, sys_reset_n)
    begin
        if sys_reset_n = '0' then
            event_sync <= "00";
            seen <= '0';
            timestamp <= (others => '0');
        elsif rising_edge(sys_clk) then
            event_sync <= event_sync(0) & sfd_toggle;
            if event_sync(1) /= seen then
                seen <= event_sync(1);
                -- Two-flop event synchronization, 100 MHz. Subtract the
                -- midpoint (not a calibrated wire latency or servo estimate).
                if phc_ns >= 25 then
                    timestamp <= std_logic_vector(phc_sec) & std_logic_vector(phc_ns-25);
                else
                    timestamp <= std_logic_vector(phc_sec-1) & std_logic_vector(phc_ns+999_999_975);
                end if;
            end if;
        end if;
    end process;
    process(ref_clk, ref_reset_n)
    begin
        if ref_reset_n = '0' then
            return_sync <= "00";
            returned <= '0';
            have_timestamp <= '0';
            ref_timestamp <= (others => '0');
        elsif rising_edge(ref_clk) then
            return_sync <= return_sync(0) & seen;
            if return_sync(1) /= returned then
                returned <= return_sync(1);
                have_timestamp <= '1';
                ref_timestamp <= timestamp;
            end if;
        end if;
    end process;
end architecture;
