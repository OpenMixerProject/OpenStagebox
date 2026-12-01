-- SPDX-License-Identifier: GPL-3.0-only
-- Copyright 2025 OpenMixerProject
-- Adapted from OpenAudioFPGA rtl/periph/spi_tx.vhd at
-- 8d5d4f84afa1fb02b9b96bcfa7433b9ae60a5903 (originally OpenX32).
library ieee;
use ieee.std_logic_1164.all;

-- Three-byte, MSB-first SPI write. Keep the state on the fabric clock;
-- step advances it once per SPI half period.
entity spi_tx is
    port (
        clk, reset_n, step, i_start : in std_logic;
        i_address, i_map, i_data : in std_logic_vector(7 downto 0);
        o_ncs, o_cclk, o_cdata : out std_logic;
        o_done : out std_logic  -- high on the fabric edge that releases CS
    );
end entity;

architecture rtl of spi_tx is
    type state_t is (idle, tx, cleanup);
    signal state : state_t;
    signal tx_data : std_logic_vector(23 downto 0);
    signal tx_counter : natural range 1 to 24;
begin
    o_done <= '1' when state = cleanup and step = '1' else '0';

    process(clk, reset_n)
    begin
        if reset_n = '0' then
            state <= idle;
            o_ncs <= '1'; o_cclk <= '0'; o_cdata <= '0';
        elsif rising_edge(clk) then
            if step = '1' then
                case state is
                    when idle =>
                        if i_start = '1' then
                            tx_data <= i_address & i_map & i_data;
                            o_ncs <= '0'; o_cdata <= i_address(7);
                            tx_counter <= 1;
                            state <= tx;
                        end if;
                    when tx =>
                        if o_cclk = '0' then
                            o_cclk <= '1';
                        else
                            o_cclk <= '0';
                            if tx_counter = 24 then
                                state <= cleanup;
                            else
                                o_cdata <= tx_data(23-tx_counter);
                                tx_counter <= tx_counter+1;
                            end if;
                        end if;
                    when cleanup =>
                        o_ncs <= '1'; o_cdata <= '0';
                        state <= idle;
                end case;
            end if;
        end if;
    end process;
end architecture;
