library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.env.all;
use work.audioclks_pkg.all;

entity tb_s16_aes67_pcm is
end entity;

architecture sim of tb_s16_aes67_pcm is
    subtype byte is std_logic_vector(7 downto 0);
    subtype pcm is std_logic_vector(23 downto 0);
    type packet is array (0 to 1205) of byte;
    type pair_of_ints is array (0 to 1) of integer;
    constant epoch : unsigned(31 downto 0) := x"ffffffc0";
    constant delay_samples : integer := 112;
    constant source_ip : std_logic_vector(31 downto 0) := x"c0a80111";

    signal clk, mac_clk, reset_n, audio_ready : std_logic := '0';
    signal mclk_count : unsigned(8 downto 0) := to_unsigned(1, 9);
    signal clocks : t_audio_clocks := AUDIO_CLOCKS_RESET;
    signal media : unsigned(31 downto 0) := epoch;
    signal media_index : integer;
    signal capture_valid, playback_valid, missing : std_logic := '0';
    signal capture_pcm, aes_tx : std_logic_vector(383 downto 0) := (others => '0');
    signal aes_rx, playback_pcm : std_logic_vector(191 downto 0);
    signal rx_mute : std_logic_vector(7 downto 0);

    signal tx_cfg_en, rx_cfg_en : std_logic := '0';
    signal tx_cfg_addr, rx_cfg_addr : std_logic_vector(9 downto 0) := (others => '0');
    signal tx_cfg_data, rx_cfg_data : byte := (others => '0');
    signal tx_en, tx_sent : std_logic := '0';
    signal tx_data, rx_data : byte := (others => '0');
    signal rx_ready : std_logic := '0';
    signal rx_addr : unsigned(10 downto 0);
    signal rx_packet : packet := (others => (others => '0'));
    signal rx_begin : integer := -1;
    signal tx_count : pair_of_ints := (others => 0);
    signal playback_count, missing_count : integer := 0;

    function b(n : integer) return byte is
    begin
        return std_logic_vector(to_unsigned(n, 8));
    end function;

    function sample(n, c : integer) return pcm is
    begin
        if n < 1 or n = 70 then
            return x"000000";
        end if;
        return std_logic_vector(to_unsigned((16#812345# + n*16#010105# + c*16#03150d#) mod 2**24, 24));
    end function;
begin
    clk <= not clk after 5 ns;
    mac_clk <= not mac_clk after 10 ns;
    reset_n <= '1' after 150 ns;
    media_index <= to_integer(signed(media - epoch));

    process
    begin
        wait until falling_edge(clocks.fsclk_50);
        wait until rising_edge(clk);
        audio_ready <= '1';
        wait until media_index = 251;
        audio_ready <= '0';
        wait;
    end process;

    -- Exact-average 24.576 MHz MCLK steps at 100 MHz sys_clk. RTP sample time
    -- tracks the wrap of a 512fs MCLK counter; the real divider supplies phases.
    process (clk)
        variable phase : integer := 0;
    begin
        if rising_edge(clk) and reset_n = '1' then
            phase := phase + 24576;
            if phase >= 100000 then
                phase := phase - 100000;
                mclk_count <= mclk_count + 1;
                if mclk_count = 511 then media <= media + 1; end if;
            end if;
        end if;
    end process;

    divider: entity work.wallclock_clk_div
        port map (clk => clk, mclk_i => '0', mclk_cnt_i => mclk_count, clocks_o => clocks);

    adapter: entity work.s16_aes67_pcm
        port map (
            clk => clk, reset_n => reset_n, audio_ready => audio_ready,
            fs_tdm => clocks.clk_256fs.fsclk_tdm, fs_halfduty => clocks.fsclk_50,
            capture_valid => capture_valid, capture_pcm => capture_pcm,
            playback_pcm => playback_pcm, playback_valid => playback_valid, capture_missing => missing,
            aes_tx_pcm => aes_tx, aes_rx_pcm => aes_rx, aes_rx_mute => rx_mute
        );

    tx: entity work.audio_tx_module
        generic map (
            bytes_per_sample => 3, global_channel_count => 16, max_streams => 2,
            samples_per_channel_depth => 128, ENABLE_METERING => false,
            TDM_INPUT => false, TDM_INPUTS => 1, TDM_CONFIG => tdm8_adc_config
        )
        port map (
            sys_clk => clk, ctrl_plane_clk => clk, rst_n => reset_n,
            audioclocks_i => clocks.clk_256fs, fs_halfduty_clk_i => clocks.fsclk_50,
            cfg_wr_en_i => tx_cfg_en, cfg_wr_addr_i => tx_cfg_addr, cfg_wr_data_i => tx_cfg_data,
            mac_tx_clock => mac_clk, mac_tx_busy => tx_en, mac_tx_byte_sent => tx_sent,
            mac_audio_allow_i => '1', metering_clear_i => '0', audio_i => aes_tx,
            ip_addr_i => source_ip, mac_addr_i => x"020000000011", media_clock_i => std_logic_vector(media),
            tx_en_o => tx_en, tx_req_o => open, metering_clip_o => open, metering_signal_o => open,
            tx_data_o => tx_data, mac_speed_i => "10"
        );

    rx: entity work.rx_ringbuffer
        generic map (
            audio_buffer_sample_depth => 256, global_channel_count => 8, bytes_per_sample => 3,
            max_streams => 1, ENABLE_METERING => false, PARALLEL_OUT => true,
            TDM_OUTPUTS => 1, TDM_CONFIG => tdm8_dac_config
        )
        port map (
            sys_clk => clk, reset_n => reset_n, audio_out => aes_rx, tdm_out => open,
            audioclocks_i => clocks.clk_256fs, media_clock_i => std_logic_vector(media),
            eth_read_addr_o => rx_addr, eth_read_data_i => rx_data, packet_ready_i => rx_ready,
            stream_config_wr_clk_i => clk, stream_config_wr_en_i => rx_cfg_en,
            stream_config_addr_i => rx_cfg_addr, stream_config_data_i => rx_cfg_data,
            metering_signal_o => open, metering_clip_o => open, metering_clear_i => '0', mute_channels_o => rx_mute
        );

    process (clk)
    begin
        if rising_edge(clk) then
            if to_integer(rx_addr) <= rx_packet'high then rx_data <= rx_packet(to_integer(rx_addr));
            else rx_data <= x"00"; end if;
        end if;
    end process;

    -- Minimal emulation of the upstream control plane's TX/RX config RAM writes.
    process
        variable d : byte;
    begin
        wait until reset_n = '1';
        for s in 0 to 1 loop
            for offset in 0 to 31 loop
                case offset is
                    when 0 => d := b(s);
                    when 1 => d := x"ef";
                    when 2 => d := x"45";
                    when 3 => d := x"67";
                    when 4 => d := b(s+1);
                    when 5 => d := x"08";
                    when 6 => d := x"30";
                    when 7 to 14 => d := b(s*8+offset-7);
                    when 16 => d := x"a1";
                    when 17 => d := x"b2";
                    when 18 => d := x"c3";
                    when 19 => d := b(s+1);
                    when others => d := x"00";
                end case;
                wait until falling_edge(clk);
                tx_cfg_addr <= std_logic_vector(to_unsigned(32*s+offset, 10));
                tx_cfg_data <= d;
                tx_cfg_en <= '1';
            end loop;
        end loop;
        wait until falling_edge(clk);
        tx_cfg_en <= '0';

        for offset in 0 to 31 loop
            case offset is
                when 0 => d := x"ef";
                when 1 => d := x"45";
                when 2 => d := x"67";
                when 3 => d := x"02";
                when 4 => d := x"13";
                when 5 => d := x"8c";
                when 6 to 13 => d := b(13-offset); -- Check a deliberately reversed RX route.
                when 14 => d := x"08";
                when 15 => d := b(delay_samples);
                when 16 => d := x"30";
                when others => d := x"00";
            end case;
            wait until falling_edge(clk);
            rx_cfg_addr <= std_logic_vector(to_unsigned(offset, 10));
            rx_cfg_data <= d;
            rx_cfg_en <= '1';
        end loop;
        wait until falling_edge(clk);
        rx_cfg_en <= '0';
        wait;
    end process;

    process
    begin
        wait until falling_edge(clocks.fsclk_50);
        wait until rising_edge(clk); -- Qualification is registered at the midpoint.
        wait until falling_edge(clk);
        if media_index+1 /= 70 then
            for c in 0 to 15 loop
                capture_pcm(383-24*c downto 360-24*c) <= sample(media_index+1, c);
            end loop;
            capture_valid <= '1';
            wait until falling_edge(clk);
            capture_valid <= '0';
            capture_pcm <= (others => 'X'); -- No bus lifetime beyond the staging strobe.
        end if;
    end process;

    process
        variable p : packet;
        variable stream, start : integer;
        variable stamp : unsigned(31 downto 0);
        variable seq : unsigned(15 downto 0);
        variable last_start : pair_of_ints := (others => -1);
        variable last_seq : pair_of_ints := (others => 0);
        variable expected : pcm;
        variable offset : integer;
    begin
        wait until tx_en = '1';
        for j in p'range loop
            assert tx_en = '1' report "premature end of TX frame" severity failure;
            p(j) := tx_data;
            for cycle in 1 to 3 loop  -- 1 byte / 80 ns including the strobe cycle
                wait until falling_edge(mac_clk);
            end loop;
            tx_sent <= '1';
            wait until falling_edge(mac_clk);
            tx_sent <= '0';
        end loop;
        wait until rising_edge(mac_clk);
        wait for 1 ns;
        assert tx_en = '0' report "unexpected extra TX byte" severity failure;
        assert p(42) = x"80" and p(43) = x"61" and p(16) & p(17) = x"04a8"
            and p(36) & p(37) = x"138c" and p(38) & p(39) = x"0494"
            report "unexpected IPv4/UDP/RTP header" severity failure;
        stream := to_integer(unsigned(p(53))) - 1;
        assert stream = 0 or stream = 1 report "unknown SSRC" severity failure;
        assert p(50) & p(51) & p(52) = x"a1b2c3" and p(30) & p(31) & p(32) = x"ef4567"
            and p(33) = b(stream+1)
            report "wrong multicast address or SSRC" severity failure;
        stamp := unsigned(std_logic_vector'(p(46) & p(47) & p(48) & p(49)));
        start := to_integer(signed(stamp - epoch));
        seq := unsigned(std_logic_vector'(p(44) & p(45)));
        if stream = 1 then
            assert tx_count(0) = tx_count(1)+1 and start = last_start(0)
                report "simultaneously due A/B packets did not share their capture timestamp" severity failure;
        end if;
        if tx_count(stream) /= 0 then
            assert start = last_start(stream)+48 and to_integer(seq) = last_seq(stream)+1
                report "noncontiguous RTP stream" severity failure;
        end if;
        for n in 0 to 47 loop
            for c in 0 to 7 loop
                expected := sample(start+n, stream*8+c);
                offset := 54 + (8*n+c)*3;
                assert p(offset) & p(offset+1) & p(offset+2) = expected
                    report "TX sample=" & integer'image(start+n) & " channel=" & integer'image(stream*8+c)
                        & " expected=" & to_hstring(expected) & " got=" & to_hstring(p(offset) & p(offset+1) & p(offset+2))
                    severity failure;
            end loop;
        end loop;
        if stream = 1 and tx_count(stream) = 2 then
            -- A stereo packet on the same return tuple must not fill the underrun.
            for n in 0 to 47 loop
                p(54+6*n to 59+6*n) := p(54+24*n to 59+24*n);
            end loop;
            p(16) := x"01"; p(17) := x"48";
            p(38) := x"01"; p(39) := x"34";
            rx_packet <= p;
            rx_ready <= not rx_ready;
        elsif stream = 1 and tx_count(stream) < 2 then
            rx_packet <= p;
            rx_ready <= not rx_ready;
            if tx_count(stream) = 0 then rx_begin <= start + delay_samples; end if;
        end if;
        last_start(stream) := start;
        last_seq(stream) := to_integer(seq);
        tx_count(stream) <= tx_count(stream)+1;
    end process;

    process
        variable expected : std_logic_vector(playback_pcm'range);
    begin
        wait until falling_edge(clk);
        if missing = '1' then
            assert media_index = 70 report "unexpected missing capture" severity failure;
            missing_count <= missing_count + 1;
        end if;
        if playback_valid = '1' then
            expected := (others => '0');
            if rx_begin >= 0 and media_index >= rx_begin and media_index < rx_begin+96 then
                for c in 0 to 7 loop
                    expected(191-24*c downto 168-24*c) := sample(media_index-delay_samples, 15-c);
                end loop;
                playback_count <= playback_count+1;
            end if;
            assert playback_pcm = expected
                report "RX frame=" & integer'image(media_index) & " expected=" & to_hstring(expected)
                    & " got=" & to_hstring(playback_pcm) severity failure;
        end if;
        if audio_ready = '0' then
            assert playback_valid = '0' and playback_pcm = (playback_pcm'range => '0')
                report "playback not muted on loss of qualification" severity failure;
        end if;
    end process;

    process
    begin
        wait until media_index = 252 for 6 ms;
        assert media_index = 252 and tx_count(0) >= 4 and tx_count(1) >= 4
            and playback_count = 96 and missing_count = 1
            report "incomplete exercise: frame=" & integer'image(media_index)
                & " A=" & integer'image(tx_count(0)) & " B=" & integer'image(tx_count(1))
                & " playback=" & integer'image(playback_count) & " missing=" & integer'image(missing_count)
            severity failure;
        report "PASS: 16 TX, 8 RX, wrong-stride RTP rejection, wrap and mute";
        finish;
    end process;
end architecture;
