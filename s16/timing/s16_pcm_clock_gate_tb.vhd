library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.audioclks_pkg.all;
use work.wallclock_signals_pkg.all;

entity s16_pcm_clock_gate_tb is
end entity;

architecture sim of s16_pcm_clock_gate_tb is
    signal clk, reset_n, adapter_reset_n, set_time : std_logic := '0';
    signal wc : t_wallclock_signals := WALLCLOCK_SIGNALS_UNDRIVEN;
    signal clocks : t_audio_clocks;
    signal phase_locked, armed : std_logic;
    signal status : std_logic_vector(5 downto 0) := (others => '0');
    signal media : unsigned(31 downto 0);
begin
    clk <= not clk after 4 ns;

    wc.wallclock_set_i <= set_time;
    wc.wallclock_seconds_i <= std_logic_vector(to_unsigned(89_478, 48));
    wc.wallclock_nanoseconds_i <= std_logic_vector(to_unsigned(484_000_000, 30));
    wc.wallclock_do_phasejump_i <= '0';
    wc.freq_correction_ppb_i <= (others => '0');
    wc.nco_ppb_adj_i <= (others => '0');
    wc.nco_ppb_adj_valid_i <= '0';

    upstream : entity work.wallclock
        port map (
            clk => clk, reset_n => reset_n, wallclock_signals => wc,
            second_pulse_o => open, media_clock_o => media, audio_mclk_o => open,
            sample_pulse_o => open, ms_pulse_o => open, clocks_o => clocks,
            phase_locked_o => phase_locked, mclk_cnt_o => open,
            media_edge_tick_o => open, ppb_adj_dbg_o => open, ppb_trim_dbg_o => open,
            bias_dbg_o => open, sample_pulse_int_o => open, nco_phase_dbg_o => open,
            nco_inc_dbg_o => open, vcxo_pump_o => open, vcxo_locked_o => open,
            vcxo_phase_err_dbg_o => open, vcxo_pump_dbg_o => open, pin_clocks_o => open
        );

    dut : entity work.s16_pcm_clock_gate
        port map (
            sys_clk_i => clk, reset_n_i => adapter_reset_n, fsclk_50_i => clocks.fsclk_50,
            mac_link_up_i => status(0), ptp_is_follower_i => status(1),
            ptp_configured_i => status(2), ptp_servo_locked_i => status(3),
            ptp_parent_fresh_i => status(4), audio_phase_locked_i => phase_locked and status(5),
            pcm_armed_o => armed
        );

    test : process
        variable snapshot : unsigned(31 downto 0);

        procedure next_capture is
        begin
            wait until rising_edge(clocks.clk_256fs.fsclk_tdm);
            wait until rising_edge(clk); -- edge as sampled by the parallel TX path
        end procedure;

        procedure next_half_frame is
        begin
            wait until falling_edge(clocks.fsclk_50);
            wait until rising_edge(clk); -- edge as sampled by TX media-time latch
            snapshot := media;
            wait for 1 ns;
        end procedure;

        variable prior : unsigned(31 downto 0);
        variable wraps : natural := 0;
        variable nsec  : natural;
    begin
        wait for 100 ns;
        reset_n <= '1';
        adapter_reset_n <= '1';
        set_time <= '1';
        wait for 48 ns;
        set_time <= '0';
        wait until phase_locked = '1';
        next_half_frame;
        assert armed = '0' report "phase lock alone must not arm the adapter" severity failure;

        -- Qualify during the low half: the intervening capture is too early.
        status <= (others => '1');
        next_capture;
        assert armed = '0' report "armed before the qualifying falling edge" severity failure;
        next_half_frame;
        assert armed = '1' report "did not arm on the qualifying falling edge" severity failure;
        assert snapshot > x"FFFFFFC0" report "test did not start before media wrap" severity failure;
        prior := snapshot;

        for frame in 1 to 80 loop
            next_capture;
            assert armed = '1' report "next TX frame was not armed" severity failure;
            next_half_frame;
            assert snapshot = prior + 1 report "TX half-frame snapshot skipped or repeated a tick" severity failure;
            -- Test the real media word away from fractional sample edges. The
            -- exact epoch base is 89478 * 48000 = 0xffffa500 modulo 2^32.
            nsec := to_integer(wc.wallclock_nanoseconds_o);
            assert snapshot = unsigned'(x"FFFFA500") + to_unsigned(nsec * 3 / 62_500, 32)
                report "TX half-frame snapshot is not the PTP media epoch" severity failure;
            if prior = x"FFFFFFFF" and snapshot = 0 then
                wraps := wraps + 1;
            end if;
            prior := snapshot;
        end loop;
        assert wraps = 1 report "did not observe the 32-bit media wrap" severity failure;

        for fault in status'range loop
            status(fault) <= '0';
            wait until rising_edge(clk);
            wait for 1 ns;
            assert armed = '0' report "adapter stayed armed after a lock loss" severity failure;
            next_half_frame;
            assert armed = '0' report "armed with an unhealthy status input" severity failure;
            status(fault) <= '1';
            next_capture;
            assert armed = '0' report "rearmed before a new half-frame edge" severity failure;
            next_half_frame;
            assert armed = '1' report "did not rearm on a new half-frame edge" severity failure;
        end loop;

        adapter_reset_n <= '0';
        wait for 1 ns;
        assert armed = '0' report "reset did not disarm" severity failure;
        adapter_reset_n <= '1';
        next_capture;
        assert armed = '0' report "reset recovery did not wait for a falling edge" severity failure;
        report "S16 PCM gate and upstream media wrap passed";
        std.env.stop;
        wait;
    end process;

    timeout : process
    begin
        wait for 4 ms;
        assert false report "S16 timing test timed out" severity failure;
    end process;
end architecture;
