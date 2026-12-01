library ieee;
use ieee.std_logic_1164.all;
use std.env.all;

entity tb_s16_converter_tdm is
end entity;

architecture sim of tb_s16_converter_tdm is
    subtype sample is std_logic_vector(23 downto 0);
    type bank is array (0 to 7) of sample;
    constant a6 : bank := (x"812947", x"0d43b2", x"5684f1", x"aed901",
                           x"3b2d76", x"f1b419", x"426837", x"cae580");
    constant b6 : bank := (x"2c7648", x"96bc53", x"71e02a", x"051c3d",
                           x"a5936c", x"69a581", x"df6203", x"314a8f");
    constant playback : std_logic_vector(191 downto 0) :=
        x"571ab3e0cd81023ae6b6cf4d779c09840a321e77499650db";
    signal clk, reset_n, audio_ready, bclk, fs, dac, valid : std_logic := '0';
    signal adc : std_logic_vector(1 downto 0) := "00";
    signal pcm : std_logic_vector(383 downto 0);
begin
    clk <= not clk after 5 ns;
    dut : entity work.s16_converter_tdm
        port map (clk, reset_n, audio_ready, bclk, fs, adc, dac, pcm, valid, playback);

    process
        variable invert_frame : sample := (others => '0');
    begin
        wait until rising_edge(clk);
        reset_n <= '1';
        audio_ready <= '1';
        wait for 40 ns;
        -- The ADC sees FS high at the early rising edge. The slot 0 MSB
        -- is launched at the following falling edge, not at the FS edge.
        fs <= '1';
        wait for 40 ns;
        bclk <= '1';
        wait for 40 ns;
        for frame in 0 to 1 loop
            fs <= '0';
            for slot in 0 to 7 loop
                for bit_pos in 0 to 31 loop
                    bclk <= '0';
                    -- Advance FS into the final padding cell: 256 BCLKs per frame.
                    if frame = 0 and slot = 7 and bit_pos = 31 then fs <= '1'; end if;
                    if bit_pos < 24 then
                        adc <= (b6(slot)(23-bit_pos) xor invert_frame(0)) &
                               (a6(slot)(23-bit_pos) xor invert_frame(0)) after 3 ns;
                    else
                        adc <= "11" after 3 ns; -- distinguish padding from sample bits
                    end if;
                    wait for 40 ns;
                    bclk <= '1';
                    if bit_pos < 24 then
                        assert dac = playback(191-24*slot-bit_pos) report "DAC bit moved" severity failure;
                    else
                        assert dac = '0' report "DAC padding changed" severity failure;
                    end if;
                    wait for 11 ns;
                    if slot = 7 and bit_pos = 23 then
                        assert valid = '1' report "frame not valid after the final rising sample edge" severity failure;
                        for channel in 0 to 7 loop
                            assert pcm(383-24*channel downto 360-24*channel) = (a6(channel) xor invert_frame)
                                report "A6 capture mismatch at slot " & integer'image(channel) severity failure;
                            assert pcm(191-24*channel downto 168-24*channel) = (b6(channel) xor invert_frame)
                                report "B6 capture mismatch at slot " & integer'image(channel) severity failure;
                        end loop;
                    else
                        assert valid = '0' report "capture valid outside the last sample bit" severity failure;
                    end if;
                    wait for 10 ns;
                    assert valid = '0' report "capture valid exceeded one system cycle" severity failure;
                    wait for 19 ns;
                end loop;
            end loop;
            invert_frame := not invert_frame;
        end loop;
        report "PASS: two asymmetric ADC banks, rising capture, eight slots, and unchanged DAC timing";
        finish;
    end process;
end architecture;
