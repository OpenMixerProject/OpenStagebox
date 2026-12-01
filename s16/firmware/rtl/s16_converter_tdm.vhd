library ieee;
use ieee.std_logic_1164.all;

-- Candidate converter profile: pulse one bit before slot 0; 8 slots of
-- 32 bits, 24-bit MSB first. M8000/CS5368 TDM is sampled on rising BCLK;
-- DAC playback is driven on falling BCLK.
-- All clocks here are registered outputs of the same sys_clk clock tree.
entity s16_converter_tdm is
    port (
        clk, reset_n, audio_ready, bclk, fs_early : in std_logic;
        adc_data : in std_logic_vector(1 downto 0);
        dac_data : out std_logic;
        capture_pcm : out std_logic_vector(383 downto 0);
        capture_valid : out std_logic;
        playback_pcm : in std_logic_vector(191 downto 0)
    );
end entity;

architecture rtl of s16_converter_tdm is
    signal prev_bclk, prev_fs, active, dac : std_logic;
    signal bit_index : natural range 0 to 256;
    signal lane0, lane1, outgoing : std_logic_vector(191 downto 0);
begin
    dac_data <= dac when audio_ready = '1' and reset_n = '1' else '0';
    -- P0AJA main X6 pins 8/10 return the first/daughter card's ADC data
    -- on A6/B6 respectively. Preserve that bank order and wire slot order.
    capture_pcm <= lane0 & lane1;

    process(clk, reset_n)
    begin
        if reset_n = '0' then
            prev_bclk <= '0';
            prev_fs <= '0';
            active <= '0';
            dac <= '0';
            capture_valid <= '0';
            bit_index <= 0;
        elsif rising_edge(clk) then
            prev_bclk <= bclk;
            prev_fs <= fs_early;
            capture_valid <= '0';
            if audio_ready /= '1' then
                active <= '0';
                dac <= '0';
            elsif fs_early = '1' and prev_fs = '0' then
                active <= '1';
                bit_index <= 0;
                outgoing <= playback_pcm;
            elsif active = '1' and prev_bclk = '1' and bclk = '0' then
                -- The first falling edge follows the early FS edge. This
                -- drives the first DAC bit for the following rising edge.
                dac <= '0';
                if bit_index = 256 then
                    active <= '0';
                elsif bit_index mod 32 < 24 then
                    dac <= outgoing(191);
                    outgoing <= outgoing(190 downto 0) & '0';
                end if;
                if bit_index < 256 then bit_index <= bit_index+1; end if;
            elsif active = '1' and prev_bclk = '0' and bclk = '1' then
                -- The preceding falling edge advanced bit_index, so index 1
                -- is slot 0's MSB and index 0 is still the early FS cell.
                if bit_index /= 0 and (bit_index-1) mod 32 < 24 then
                    lane0 <= lane0(190 downto 0) & adc_data(0);
                    lane1 <= lane1(190 downto 0) & adc_data(1);
                    if bit_index = 248 then capture_valid <= '1'; end if;
                end if;
            end if;
        end if;
    end process;
end architecture;
