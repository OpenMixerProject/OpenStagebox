library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.env.all;
use work.audioclks_pkg.all;
use work.s16_endpoint_profile.all;
use work.wallclock_signals_pkg.all;

entity tb_s16_aes67_top is
    generic (software_ptp : boolean := true; rtp_test : boolean := false; rmii_test : boolean := false;
             ptp_test : boolean := false; bridge_test : boolean := false);
end entity;

architecture sim of tb_s16_aes67_top is
    signal clk, eth_clk, reset_n : std_logic := '0';
    signal ref_clk, crs_dv, rx_er, tx_en_rmii, rx_error_mii : std_logic := '0';
    signal rxd_rmii, txd_rmii : std_logic_vector(1 downto 0) := "00";
    signal b_crs, b_tx_en : std_logic := '0';
    signal b_rxd, b_txd : std_logic_vector(1 downto 0) := "00";
    signal bridge_overflow, bridge_invalid : std_logic_vector(0 to 2);
    signal b_pairs : natural := 0;
    signal contention_seen, duplex_seen : boolean := false;
    signal local_seen : std_logic_vector(0 to 1) := "00";
    signal bridge_drops, bridge_bad : natural := 0;
    signal phy_clk, phy_tx_en, phy_rx_en, follower, leader, configured, locked, phase_locked, parent_obs : std_logic;
    signal fresh, servo_locked : std_logic;
    constant sync_timeout_us : positive := 140;
    signal phy_tx, phy_rx : std_logic_vector(3-2*boolean'pos(ptp_test) downto 0);
    signal parent_id : std_logic_vector(63 downto 0);
    signal measured_offset, measured_delay : std_logic_vector(31 downto 0);
    signal phc_ns : unsigned(29 downto 0);
    signal phc_sec : unsigned(47 downto 0);
    signal frequency : signed(19 downto 0);
    constant gm : std_logic_vector(63 downto 0) := x"1020304050607080";
    constant delay_slot : natural := 8;
    constant ptp_mac : std_logic_vector(47 downto 0) := x"0200000000" & std_logic_vector(to_unsigned(8*delay_slot+1,8));
    signal endpoint_mac : std_logic_vector(47 downto 0);
    signal audio : t_audio_clocks;
    signal selected : t_audio_clocks_selected;
    signal tx_pcm : std_logic_vector(383 downto 0);
    signal rx_pcm, playback : std_logic_vector(191 downto 0);
    signal rx_mute : std_logic_vector(7 downto 0);
    signal play_valid, capture_missing, linkup, mii_tx_en : std_logic;
    signal wallclock : t_wallclock_signals := WALLCLOCK_SIGNALS_UNDRIVEN;

    subtype octet is std_logic_vector(7 downto 0);
    type bytes is array (natural range <>) of octet;
    subtype pcm24 is std_logic_vector(23 downto 0);
    constant body_size : natural := 54 + 48*8*3;
    constant wire_size : natural := 8 + body_size + 4;
    constant return_stamp : natural := 80;
    constant return_delay : natural := 24;
    constant missing_capture_stamp : natural := 70;
    constant second_return_stamp : natural := return_stamp+96;
    constant tx_ip : std_logic_vector(31 downto 0) := x"c0a80111";
    constant rx_ip : std_logic_vector(31 downto 0) := x"ef12345a";

    function b(n : natural) return octet is
    begin
        return std_logic_vector(to_unsigned(n, 8));
    end function;

    function capture_sample(n, c : natural) return pcm24 is
    begin
        return std_logic_vector(to_unsigned((16#812345# + n*16#010105# + c*16#03150d#) mod 2**24, 24));
    end function;

    function return_sample(n, c : natural) return pcm24 is
    begin
        return std_logic_vector(to_unsigned((16#ed9713# - n*16#008127# - c*16#0f0311#) mod 2**24, 24));
    end function;

    -- Reference wire arithmetic, independent of the upstream packages.
    function checksum(p : bytes; seed : natural := 0) return std_logic_vector is
        variable sum : natural := seed;
    begin
        for j in 0 to (p'length+1)/2-1 loop
            sum := sum + 256*to_integer(unsigned(p(p'low+2*j)));
            if 2*j+1 < p'length then
                sum := sum + to_integer(unsigned(p(p'low+2*j+1)));
            end if;
        end loop;
        while sum > 65535 loop
            sum := sum/65536 + sum mod 65536;
        end loop;
        return std_logic_vector(to_unsigned(65535-sum, 16));
    end function;

    function fcs(p : bytes) return std_logic_vector is
        variable crc : unsigned(31 downto 0) := (others => '1');
        constant poly : unsigned(31 downto 0) := x"edb88320";
    begin
        for j in p'range loop
            crc := crc xor resize(unsigned(p(j)), 32);
            for k in 0 to 7 loop
                if crc(0) = '1' then crc := shift_right(crc, 1) xor poly;
                else crc := shift_right(crc, 1); end if;
            end loop;
        end loop;
        return std_logic_vector(not crc);
    end function;

    function stamp_at_midpoint(ns : unsigned) return natural is
    begin
        -- Test remains within second zero; measure time independently of RTP.
        return to_integer(ns)*48/1_000_000;
    end function;

    constant request_body : std_logic_vector(511 downto 0) :=
        x"02000000001102000000002208060001080006040001020000000022c0a80122000000000000c0a801110102030405060708090a0b0c0d0e0f10111213141516";
    constant reply_body : std_logic_vector(511 downto 0) :=
        x"02000000002202000000001108060001080006040002020000000011c0a80111020000000022c0a801220102030405060708090a0b0c0d0e0f10111213141516";
    constant prefix : std_logic_vector(63 downto 0) := x"55555555555555d5";
    -- FCS fixtures calculated independently with zlib.crc32, little-endian.
    constant request_wire : std_logic_vector(607 downto 0) := prefix & request_body & x"f5934a4e";
    constant second_wire : std_logic_vector(607 downto 0) := prefix & request_body(511 downto 8) & x"9ccbf92743";
    constant reply_wire : std_logic_vector(607 downto 0) := prefix & reply_body & x"5b00a4b8";
    function byte_at(v : std_logic_vector; i : natural) return octet is
    begin
        return v(v'left - 8*i downto v'left - 8*i - 7);
    end function;

    function peer_frame(stamp, seq : natural; corrupt : boolean) return bytes is
        -- 239.18.52.90:5012, PT 97, SSRC 0x9876abcd. Different source,
        -- destination, stream identity, and sample pattern than either TX.
        constant header : std_logic_vector(431 downto 0) :=
            x"01005e12345a0200000000be0800450004a82468000040110000c0a801beef12345a234513940494000080610000000000009876abcd";
        variable p : bytes(0 to wire_size-1) := (others => x"00");
        variable value : pcm24;
        variable crc : std_logic_vector(31 downto 0);
        variable word16 : std_logic_vector(15 downto 0);
    begin
        for i in 0 to 7 loop p(i) := byte_at(prefix, i); end loop;
        for i in 0 to 53 loop p(8+i) := byte_at(header, i); end loop;
        p(52 to 53) := (b(seq/256), b(seq mod 256));
        p(54 to 57) := (b(stamp/2**24), b(stamp/2**16 mod 256), b(stamp/256 mod 256), b(stamp mod 256));
        for n in 0 to 47 loop
            for c in 0 to 7 loop
                value := return_sample(stamp+n, c);
                for k in 0 to 2 loop p(62+3*(8*n+c)+k) := byte_at(value,k); end loop;
            end loop;
        end loop;
        word16 := checksum(p(22 to 41));
        p(32 to 33) := (word16(15 downto 8), word16(7 downto 0));
        word16 := checksum(p(42 to 7+body_size),
            16#c0a8# + 16#01be# + 16#ef12# + 16#345a# + 17 + 1172);
        p(48 to 49) := (word16(15 downto 8), word16(7 downto 0));
        crc := fcs(p(8 to 7+body_size));
        for i in 0 to 3 loop p(8+body_size+i) := byte_at(crc, 3-i); end loop;
        if corrupt then p(p'high) := p(p'high) xor x"01"; end if;
        return p;
    end function;

    function transit_frame(src, id, size : natural) return bytes is
        variable p : bytes(0 to size+7);
        variable crc : std_logic_vector(31 downto 0);
    begin
        for i in 0 to 7 loop p(i) := byte_at(prefix,i); end loop;
        for i in 8 to p'high-4 loop p(i) := b((i*17+id*31+src*71) mod 256); end loop;
        p(8 to 21) := (x"02",x"00",x"00",x"00",x"10",b(1-src),x"02",x"00",x"00",x"00",x"10",b(src),x"88",x"b5");
        crc := fcs(p(8 to p'high-4));
        for i in 0 to 3 loop p(p'high-3+i) := byte_at(crc,3-i); end loop;
        return p;
    end function;

    signal rxd, txd, rx_data, mii_in : octet := x"00";
    signal tx_data : octet := x"00";
    signal rxd_valid, mii_in_valid, tx_request, tx_enable : std_logic := '0';
    signal tx_allow, tx_sent, rx_toggle, rx_we, tx_clk, rx_clk : std_logic;
    signal rx_index, rx_length : unsigned(10 downto 0);
    signal rx_buffer : bytes(0 to 127);
    signal tx_checked, mac_checked : boolean := false;
    signal audio_ready, capture_valid, tx_cfg_en, rx_cfg_en : std_logic := '0';
    signal capture : std_logic_vector(383 downto 0) := (others => '0');
    signal tx_cfg_addr, rx_cfg_addr : std_logic_vector(9 downto 0) := (others => '0');
    signal tx_cfg_data, rx_cfg_data : octet := x"00";
    signal first_capture : natural := 0;
    signal tx_pairs, return_count, missing_count : natural := 0;
    signal missing_on_wire : std_logic_vector(1 downto 0) := "00";
begin
    clk <= not clk after 5 ns;
    reset_n <= '1' after 1 us;

    direct_mii : if not rmii_test generate
        eth_clk <= not eth_clk after 20 ns;
        rxd <= mii_in;
        rxd_valid <= mii_in_valid;
        rx_error_mii <= '0';
    end generate;

    rmii_clock : if rmii_test generate
        ref_clk <= not ref_clk after 10 ns;
    end generate;
    port_a : if rmii_test and not bridge_test generate
        rxd(7 downto 4) <= "0000";
        bridge : entity work.s16_rmii_port_a
            port map (ref_clk, reset_n, crs_dv, rx_er, rxd_rmii, tx_en_rmii, txd_rmii,
                eth_clk, mii_tx_en, txd(3 downto 0), rxd_valid, rx_error_mii, rxd(3 downto 0));
        process
        begin
            wait for 500 ns;
            assert tx_en_rmii = '0' and txd_rmii = "00" and eth_clk = '0' and rxd_valid = '0'
                report "RMII not idle during reset" severity failure;
            wait until rising_edge(eth_clk);
            assert now = 1010 ns report "unexpected first MII edge after reset" severity failure;
            wait until rising_edge(eth_clk);
            assert now = 1050 ns report "MII clock is not REF_CLK / 2" severity failure;
            wait;
        end process;
    end generate;

    switched : if bridge_test generate
        assert rmii_test and rtp_test and software_ptp severity failure;
        rxd(7 downto 4) <= "0000";
        dut : entity work.s16_ethernet_bridge
            port map (ref_clk, reset_n, crs_dv, rx_er, b_crs, '0', rxd_rmii, b_rxd,
                      tx_en_rmii, b_tx_en, txd_rmii, b_txd,
                      eth_clk, mii_tx_en, txd(3 downto 0), rxd_valid, rx_error_mii, rxd(3 downto 0),
                      bridge_overflow, bridge_invalid);
        mac_checked <= true after 65 us;
        process(eth_clk)
            variable was_endpoint_tx : std_logic := '0';
        begin
            if rising_edge(eth_clk) and reset_n = '1' then
                if crs_dv = '1' and b_crs = '1' then duplex_seen <= true; end if;
                if was_endpoint_tx = '1' and mii_tx_en = '0' and tx_en_rmii = '1' and b_tx_en = '1' then
                    contention_seen <= true;
                    report "Bridge contention: endpoint completed ingress while both PHY egresses were busy at " & time'image(now);
                end if;
                was_endpoint_tx := mii_tx_en;
                if bridge_overflow /= "000" then
                    assert bridge_overflow = "100" severity failure;
                    bridge_drops <= bridge_drops+1;
                end if;
                if bridge_invalid /= "000" then
                    assert bridge_invalid = "100" severity failure;
                    bridge_bad <= bridge_bad+1;
                end if;
            end if;
        end process;
        send : for port_no in 0 to 1 generate
            signal wire_data : std_logic_vector(1 downto 0) := "00";
            signal wire_carrier : std_logic := '0';
        begin
            a_drive : if port_no = 0 generate
                rxd_rmii <= wire_data;
                crs_dv <= wire_carrier;
            else generate
                b_rxd <= wire_data;
                b_crs <= wire_carrier;
            end generate;
            process
                procedure wire_send(p : bytes) is
                begin
                    wait until falling_edge(ref_clk);
                    for i in p'range loop
                        for d in 0 to 3 loop
                            wire_data <= p(i)(2*d+1 downto 2*d);
                            wire_carrier <= '1';
                            if i >= p'high-3 and d mod 2 = 0 then wire_carrier <= '0'; end if;
                            wait until falling_edge(ref_clk);
                        end loop;
                    end loop;
                    wire_carrier <= '0';
                end procedure;
                variable local_request : bytes(0 to 75);
                variable previous_toggle : std_logic;
            begin
                if port_no = 0 then
                    wait for 110 us;
                    for i in local_request'range loop local_request(i) := byte_at(request_wire,i); end loop;
                    previous_toggle := rx_toggle;
                    wire_send(local_request);
                    wait until rx_toggle /= previous_toggle for 10 us;
                    assert rx_toggle = not previous_toggle report "local unicast did not reach endpoint" severity failure;
                    wait until falling_edge(rx_clk);
                    for i in 0 to 67 loop assert rx_buffer(i) = local_request(i+8) severity failure; end loop;
                    local_seen(port_no) <= '1';
                    wait for 666 us-now;
                    wire_send(peer_frame(32,16#4400#,true));
                    wait for 925 us-now;
                    wire_send(transit_frame(0,0,1518));
                    wait for 960 ns;
                    wire_send(transit_frame(0,1,64));
                    wait for 960 ns;
                    wire_send(transit_frame(0,2,64));
                    wait for 3666 us-now;
                    wire_send(peer_frame(second_return_stamp,16#4403#,false));
                else
                    wait for 925 us;
                    wire_send(transit_frame(1,0,1518));
                    wait for 1666 us-now;
                    wire_send(peer_frame(return_stamp,16#4401#,false));
                end if;
                wait;
            end process;
        end generate;
    end generate;

    software_csr_idle : if software_ptp generate
        wallclock.wallclock_set_i <= '0';
        wallclock.wallclock_do_phasejump_i <= '0';
        wallclock.wallclock_seconds_i <= (others => '0');
        wallclock.wallclock_nanoseconds_i <= (others => '0');
        wallclock.freq_correction_ppb_i <= (others => '0');
        wallclock.nco_ppb_adj_i <= (others => '0');
        wallclock.nco_ppb_adj_valid_i <= '0';
    end generate;

    phy_clk <= ref_clk when ptp_test else eth_clk;
    phy_tx <= txd_rmii when ptp_test else (others => '0');
    phy_rx <= rxd_rmii when ptp_test else (others => '0');
    phy_tx_en <= tx_en_rmii when ptp_test else '0';
    phy_rx_en <= crs_dv when ptp_test else '0';
    endpoint_mac <= ptp_mac when ptp_test else x"020000000011";

    core : entity work.aes67_top
        generic map (syscfg => endpoint_config(software_ptp, ptp_test),
                     BMC_GRACE_MS => 5000-4999*boolean'pos(ptp_test),
                     PTP_SYNC_TIMEOUT_US => sync_timeout_us,
                     AUDIO_PHASE_PULL_SHIFT => 14-6*boolean'pos(ptp_test))
        port map (
            sys_clk_125MHz_i => clk, enet_clk_i => eth_clk, clk_mcu_i => clk, rst_n => reset_n,
            phy_mii_rx_clk_in => phy_clk, phy_mii_tx_clk_in => phy_clk,
            phy_mii_tx_data_in => phy_tx, phy_mii_rx_data_in => phy_rx,
            phy_mii_tx_en_i => phy_tx_en, phy_mii_rx_en_i => phy_rx_en,
            mii_rx_clock_i => eth_clk, mii_tx_clock_i => eth_clk,
            mii_rx_err_i => rx_error_mii, mii_rx_dv_i => rxd_valid, mii_rxd_i => rxd,
            mii_tx_en_o => mii_tx_en, mii_txd_o => txd, enet_mdio => open,
            eth_tx_en_mcu_i => tx_enable, eth_tx_data_mcu_i => tx_data,
            eth_tx_allow_req_mcu_i => tx_request, eth_tx_allow_mcu_o => tx_allow,
            mac_tx_byte_sent_o => tx_sent, mac_tx_clock_o => tx_clk, mac_rx_clock_o => rx_clk,
            is_mcu_pkt_tog_o => rx_toggle, mac_rx_byte_we_o => rx_we,
            mac_rx_byte_index_o => rx_index, mac_rx_byte_data_o => rx_data,
            mac_received_packet_length_o => rx_length,
            mac_linkup_o => linkup,
            pll_512fs_i => '0', audioclocks_o => audio, selected_audio_clock_o => selected,
            mac_address_i => endpoint_mac, ip_address_i => tx_ip,
            ptp_announce_interval_i => x"01", ptp_clock_accuracy_i => x"fe", ptp_clock_class_i => x"ff",
            ptp_gm_prioone_i => x"ff", ptp_gm_priotwo_i => x"ff",
            ptp_log_message_interval_i => x"00", ptp_time_source_i => x"a0",
            ptp_current_leader_id_o => parent_id, ptp_is_follower_o => follower, ptp_is_leader_o => leader,
            wallclock_configured_o => configured, wallclock_locked_o => locked,
            ptp_offset_from_master_o => measured_offset, ptp_mean_path_delay_o => measured_delay,
            ptp_phc_ns_o => phc_ns, ptp_phc_sec_o => phc_sec, ptp_frequency_o => frequency,
            ptp_parent_obs_o => parent_obs, audio_phase_locked_o => phase_locked,
            ptp_parent_fresh_o => fresh, ptp_servo_locked_o => servo_locked,
            servo_warmup_samples_i => x"02", servo_lock_count_threshold_i => x"02",
            ppb_meter_start_i => '0', audio_meter_clear_i => '0',
            audio_tx_cfg_wr_en_i => tx_cfg_en, audio_tx_cfg_wr_data_i => tx_cfg_data, audio_tx_cfg_wr_addr_i => tx_cfg_addr,
            audio_rx_cfg_wr_en_i => rx_cfg_en, audio_rx_cfg_wr_data_i => rx_cfg_data, audio_rx_cfg_wr_addr_i => rx_cfg_addr,
            tdm_in => "0", tx_sample_register => tx_pcm, rx_sample_register => rx_pcm,
            rx_mute_channels_o => rx_mute, mac_resetn_i => reset_n, wallclock_signals => wallclock
        );

    pcm : entity work.s16_aes67_pcm
        port map (
            clk => clk, reset_n => reset_n, audio_ready => audio_ready,
            fs_tdm => selected.fsclk_tdm, fs_halfduty => audio.fsclk_50,
            capture_valid => capture_valid, capture_pcm => capture,
            playback_pcm => playback, playback_valid => play_valid, capture_missing => capture_missing,
            aes_tx_pcm => tx_pcm, aes_rx_pcm => rx_pcm, aes_rx_mute => rx_mute
        );

    process(rx_clk)
    begin
        -- Sample between edges to avoid differing delta delays through the
        -- exported clock, strobe and byte/index concurrent assignments.
        if falling_edge(rx_clk) and rx_we = '1' then
            if rx_index <= rx_buffer'high then
                rx_buffer(to_integer(rx_index)) <= rx_data;
            end if;
        end if;
    end process;

    ordinary_wire : if not ptp_test and not bridge_test generate
    -- Start with an independently generated RX frame, not a loopback that
    -- could hide inverse errors in TX and RX nibble order or FCS.
    process
        procedure inject(p : bytes) is
        begin
            for i in p'range loop
                wait until falling_edge(eth_clk);
                mii_in_valid <= '1';
                mii_in <= x"0" & p(i)(3 downto 0);
                wait until falling_edge(eth_clk);
                mii_in <= x"0" & p(i)(7 downto 4);
            end loop;
            wait until falling_edge(eth_clk);
            mii_in_valid <= '0';
        end procedure;
        procedure inject_rmii(frame : bytes; skip : natural;
                              phy_error, tail_toggle : boolean) is
            variable v : octet;
        begin
            for n in skip to 4*frame'length-1 loop
                v := frame(frame'low+n/4);
                rxd_rmii <= v(2*(n mod 4)+1 downto 2*(n mod 4));
                crs_dv <= '1';
                if tail_toggle and n >= 4*(frame'length-4) and n mod 2 = 0 then crs_dv <= '0'; end if;
                if phy_error and n = 220 then rx_er <= '1'; else rx_er <= '0'; end if;
                wait until falling_edge(ref_clk);
            end loop;
            rxd_rmii <= "00";
            crs_dv <= '0';
        end procedure;
        procedure check_rx(frame : std_logic_vector; previous : std_logic) is
        begin
            wait until rx_toggle /= previous for 900 ns;
            assert rx_toggle = not previous report "valid frame not delivered to MCU" severity failure;
            wait until falling_edge(rx_clk);
            assert rx_length = 73 report "unexpected RX byte count (body + FCS + timestamp)" severity failure;
            for i in 0 to 67 loop
                assert rx_buffer(i) = byte_at(frame, i+8)
                    report "RX mismatch at byte " & integer'image(i) severity failure;
            end loop;
        end procedure;
        variable before_rx : std_logic;
        variable arp : bytes(0 to 75);
        variable gap_start : time;
        variable phase_at_start : std_logic;
    begin
        -- The fixed speed is detected as a speed change after reset, which
        -- holds the upstream MAC in reset for 1000 management-clock ticks.
        wait for 45 us;
        before_rx := rx_toggle;
        for i in arp'range loop arp(i) := byte_at(request_wire,i); end loop;
        arp(75) := arp(75) xor x"01";
        if rmii_test then
            wait until falling_edge(ref_clk);
            inject_rmii(arp, 0, false, true);
            wait until rx_toggle /= before_rx for 960 ns;
            assert rx_toggle = before_rx report "bad RMII FCS reached the MCU" severity failure;
            arp(75) := arp(75) xor x"01";
            inject_rmii(arp, 0, true, false);
            wait until rx_toggle /= before_rx for 960 ns;
            assert rx_toggle = before_rx report "RMII RX_ER reached the MCU as a good frame" severity failure;

            -- CRS can assert before any recovered data. These zeros aren't preamble.
            crs_dv <= '1';
            wait for 60 ns;
            phase_at_start := eth_clk;
            inject_rmii(arp, 1, false, true);
            gap_start := now;
            check_rx(request_wire, before_rx);
            wait for gap_start + 960 ns - now; -- 96 wire bits of IFG.
            assert eth_clk /= phase_at_start report "fixture did not change dibit phase" severity failure;
            before_rx := rx_toggle;
            for i in arp'range loop arp(i) := byte_at(second_wire,i); end loop;
            inject_rmii(arp, 0, false, false);
            check_rx(second_wire, before_rx);
        else
            inject(arp);
            wait until rx_toggle /= before_rx for 3 us;
            assert rx_toggle = before_rx report "bad FCS reached the MCU" severity failure;

            arp(75) := arp(75) xor x"01";
            inject(arp);
            check_rx(request_wire, before_rx);
        end if;

        tx_request <= '1';
        wait until tx_allow = '1' for 5 us;
        assert tx_allow = '1' report "MCU TX not granted" severity failure;
        wait until falling_edge(tx_clk);
        tx_enable <= '1';
        for i in 0 to 63 loop
            tx_data <= byte_at(reply_body, i);
            -- Byte-sent is combinational look-ahead for the next rising
            -- MAC edge, not a pulse to sample after its state has advanced.
            loop
                wait until falling_edge(tx_clk);
                exit when tx_sent = '1';
                assert now < 100 us report "MCU TX did not drain" severity failure;
            end loop;
            wait until rising_edge(tx_clk);
            wait for 1 ns;
        end loop;
        tx_enable <= '0';
        tx_data <= x"00";
        tx_request <= '0';
        wait until tx_checked for 5 us;
        assert tx_checked report "no checked TX frame" severity failure;
        mac_checked <= true;
        if rtp_test then
            before_rx := rx_toggle;
            wait for 666 us - now;
            if rmii_test then
                inject_rmii(peer_frame(32, 16#4400#, true), 0, false, true);
            else
                inject(peer_frame(32, 16#4400#, true));
            end if;
            wait for 1666 us - now;
            if rmii_test then
                inject_rmii(peer_frame(return_stamp, 16#4401#, false), 0, false, true);
            else
                inject(peer_frame(return_stamp, 16#4401#, false));
            end if;
            -- Omit the middle 1 ms packet, then resume at the later timestamp.
            wait for 3666 us - now;
            if rmii_test then
                -- Shorten the preamble by one dibit to flip the SFD phase.
                inject_rmii(peer_frame(second_return_stamp, 16#4403#, false), 1, false, true);
            else
                inject(peer_frame(second_return_stamp, 16#4403#, false));
            end if;
            assert rx_toggle = before_rx report "RTP incorrectly classified as MCU traffic" severity failure;
        end if;
        wait;
    end process;

    direct_mii_tx : if not rmii_test generate
        process
            variable v : octet;
        begin
            wait until tx_enable = '1';
            wait until falling_edge(eth_clk) and mii_tx_en = '1' for 5 us;
            for n in 0 to 151 loop
                assert mii_tx_en = '1' report "truncated MII TX" severity failure;
                v := byte_at(reply_wire, n / 2);
                assert txd(3 downto 0) = v(4*(n mod 2)+3 downto 4*(n mod 2))
                    report "TX mismatch at nibble " & integer'image(n) & ": got " & to_hstring(txd) severity failure;
                wait until falling_edge(eth_clk);
            end loop;
            assert mii_tx_en = '0' report "extra MII TX bytes" severity failure;
            tx_checked <= true;
            wait;
        end process;
    end generate;

    port_a_tx : if rmii_test generate
        process
            variable v : octet;
        begin
            wait until tx_enable = '1';
            wait until rising_edge(ref_clk) and tx_en_rmii = '1' for 5 us;
            for n in 0 to reply_wire'length/2-1 loop
                v := byte_at(reply_wire, n/4);
                assert tx_en_rmii = '1' and txd_rmii = v(2*(n mod 4)+1 downto 2*(n mod 4))
                    report "RMII TX mismatch at dibit " & integer'image(n) severity failure;
                wait until rising_edge(ref_clk);
            end loop;
            assert tx_en_rmii = '0' report "extra RMII TX dibits" severity failure;
            tx_checked <= true;
            wait;
        end process;
    end generate;

    process
        variable frame_start : time;
    begin
        wait until rising_edge(selected.fsclk_tdm) for 50 us;
        assert selected.fsclk_tdm = '1' report "no upstream frame clock" severity failure;
        -- Reset can expose an initial partial frame; measure complete frames only.
        wait until rising_edge(selected.fsclk_tdm) for 25 us;
        assert selected.fsclk_tdm = '1' report "upstream frame clock did not restart" severity failure;
        for i in 1 to 4 loop
            frame_start := now;
            wait until rising_edge(selected.fsclk_tdm) for 25 us;
            assert selected.fsclk_tdm = '1' and now - frame_start >= 20.78 us
                and now - frame_start <= 20.88 us
                report "upstream frame period: " & time'image(now - frame_start) severity failure;
        end loop;
        assert linkup = '1' report "fixed-speed simulation MAC never linked" severity failure;
        assert mac_checked report "MAC frame tests did not finish" severity failure;
        assert rx_mute = x"ff" and playback = (playback'range => '0') and play_valid = '0'
            and tx_pcm = (tx_pcm'range => '0')
            report "unqualified PCM interface is not silent" severity failure;
        if software_ptp then
            assert unsigned(wallclock.wallclock_nanoseconds_o) > 50_000
                report "software PHC output does not advance" severity failure;
            assert mii_tx_en = '0' report "unexpected egress on idle software-PTP core" severity failure;
        end if;
        if bridge_test then
            null; -- Dedicated wire scoreboards below.
        elsif rmii_test then
            report "PASS: Port A RMII: all TX dibits, both RX phases at minimum IFG, CRS_DV tail, FCS and RX_ER rejection";
        else
            report "PASS: aes67_top MII TX/RX/FCS, 48 kHz output and silent 16/8 PCM; software PTP="
                & boolean'image(software_ptp);
        end if;
        if not rtp_test then finish; end if;
        wait;
    end process;

    end generate;

    wire_ptp : if ptp_test generate
        constant cadence : time := 48 us;
        constant timeout : time := sync_timeout_us * 1 us;
        signal last_observation, request_sfd : time := 0 ns;
        signal req_count : natural := 0;
        signal req_sequence : natural := 0;
        signal requester : std_logic_vector(79 downto 0);
        signal first_arm, last_arm : time := 0 ns;
        signal audio_edges : natural := 0;

        function gm_ns(t : time) return natural is
        begin
            return 80_000 + t / 1 ns + t / 100 us; -- Independent epoch, +10 ppm.
        end function;
    begin
        assert rmii_test and not software_ptp and not rtp_test severity failure;
        process(clk)
        begin
            if rising_edge(clk) then
                if parent_obs = '1' then last_observation <= now; end if;
            end if;
        end process;
        gate : entity work.s16_pcm_clock_gate
            port map (clk, reset_n, audio.fsclk_50, linkup, follower, configured, servo_locked,
                      fresh, phase_locked, audio_ready);
        capture_valid <= audio_ready;
        capture <= (others => '1');

        process(audio_ready)
        begin
            if rising_edge(audio_ready) then
                assert audio.fsclk_50 = '0' and audio.fsclk_50'last_event <= 10 ns
                    report "PCM did not arm at the falling fabric half-frame edge" severity failure;
                if first_arm = 0 ns then first_arm <= now; end if;
                last_arm <= now;
            end if;
        end process;

        process(selected.fsclk_tdm)
        begin
            if rising_edge(selected.fsclk_tdm) then audio_edges <= audio_edges+1; end if;
        end process;

        process
            variable wire : bytes(0 to 255);
            variable crc : std_logic_vector(31 downto 0);
            variable n : natural;
            variable sfd : time;
        begin
            wait until rising_edge(ref_clk) and tx_en_rmii = '1';
            n := 0;
            while tx_en_rmii = '1' loop
                wire(n/4)(2*(n mod 4)+1 downto 2*(n mod 4)) := txd_rmii;
                if n = 31 then sfd := now; end if;
                n := n+1;
                wait until rising_edge(ref_clk);
            end loop;
            assert n mod 4 = 0 and n/4 >= 98 report "short PTP egress" severity failure;
            for i in 0 to 7 loop assert wire(i) = byte_at(prefix,i) severity failure; end loop;
            crc := fcs(wire(8 to n/4-5));
            for i in 0 to 3 loop assert wire(n/4-4+i) = byte_at(crc,3-i) report "bad Delay_Req FCS" severity failure; end loop;
            assert wire(50) = x"01" and wire(51) = x"02" and wire(44)&wire(45) = x"013f"
                report "expected PTPv2 Delay_Req on wire" severity failure;
            for i in 0 to 9 loop requester(79-8*i downto 72-8*i) <= wire(70+i); end loop;
            request_sfd <= sfd;
            req_sequence <= 256*to_integer(unsigned(wire(80)))+to_integer(unsigned(wire(81)));
            req_count <= req_count+1;
        end process;

        process
            procedure send_ptp(kind, seq, stamp : natural;
                               requesting : std_logic_vector(79 downto 0) := (others => '0');
                               domain : natural := 0) is
                constant net : std_logic_vector(335 downto 0) :=
                    x"01005e0001810200000000be0800450000000000000040110000c0a801bee0000181013f013f00000000";
                variable body_bytes : bytes(0 to 105) := (others => x"00");
                variable len : natural := 44;
                variable word16 : std_logic_vector(15 downto 0);
                variable crc : std_logic_vector(31 downto 0);
                variable v : octet;
            begin
                for i in 0 to 41 loop body_bytes(i) := byte_at(net,i); end loop;
                if kind = 11 then len := 64; elsif kind = 9 then len := 54; end if;
                body_bytes(17) := b(28+len);
                body_bytes(39) := b(8+len);
                if kind /= 0 then body_bytes(35) := x"40"; body_bytes(37) := x"40"; end if;
                word16 := checksum(body_bytes(14 to 33));
                body_bytes(24 to 25) := (word16(15 downto 8), word16(7 downto 0));
                body_bytes(42 to 47) := (b(kind), x"02", x"00", b(len), b(domain), x"00");
                if kind = 0 then body_bytes(48) := x"02"; end if;
                for i in 0 to 7 loop body_bytes(62+i) := byte_at(gm,i); end loop;
                body_bytes(71) := x"01";
                body_bytes(72 to 73) := (b(seq/256), b(seq mod 256));
                case kind is
                    when 8 => body_bytes(74) := x"02";
                    when 9 => body_bytes(74) := x"03";
                    when 11 => body_bytes(74) := x"05";
                    when others => null;
                end case;
                body_bytes(75) := x"f2"; -- log2 interval -14, accelerated fixture.
                if kind = 11 then
                    body_bytes(89 to 94) := (x"10", x"06", x"20", x"00", x"01", x"10");
                    for i in 0 to 7 loop body_bytes(95+i) := byte_at(gm,i); end loop;
                    body_bytes(105) := x"20";
                else
                    for i in 0 to 3 loop body_bytes(82+i) := b(stamp / 256**(3-i) mod 256); end loop;
                    if kind = 9 then
                        for i in 0 to 9 loop body_bytes(86+i) := byte_at(requesting,i); end loop;
                    end if;
                end if;
                crc := fcs(body_bytes(0 to 41+len));
                for n in 0 to 4*(8+42+len+4)-1 loop
                    if n/4 < 8 then v := byte_at(prefix,n/4);
                    elsif n/4 < 50+len then v := body_bytes(n/4-8);
                    else v := byte_at(crc,3-(n/4-50-len)); end if;
                    rxd_rmii <= v(2*(n mod 4)+1 downto 2*(n mod 4));
                    crs_dv <= '1';
                    wait until falling_edge(ref_clk);
                end loop;
                crs_dv <= '0';
                rxd_rmii <= "00";
            end procedure;

            procedure sync_pair(seq : natural) is
                variable t1 : natural;
            begin
                wait until falling_edge(ref_clk);
                t1 := gm_ns(now + 630 ns - 100 ns);
                send_ptp(0,seq,0);
                wait for 2 us;
                send_ptp(8,seq,t1);
            end procedure;

            procedure exchange(seq : natural; correct_requester : boolean := true) is
                variable before : natural := req_count;
            begin
                sync_pair(seq);
                if req_count = before then wait until req_count > before for 20 us; end if;
                assert req_count = before+1 and req_sequence = seq
                    report "missing/mismatched Delay_Req for Sync " & integer'image(seq) severity failure;
                assert requester = x"000000fffe0000410001" report "wrong requesting port identity" severity failure;
                wait for 2 us;
                wait until falling_edge(ref_clk);
                if correct_requester then
                    send_ptp(9,seq,gm_ns(request_sfd+100 ns),requester);
                else
                    send_ptp(9,seq,gm_ns(request_sfd+100 ns),not requester);
                end if;
            end procedure;

            procedure evidence(label_text : string) is
            begin
                report label_text & " at " & time'image(now) & " offset_ns=" & integer'image(to_integer(signed(measured_offset)))
                    & " path_ns=" & integer'image(to_integer(signed(measured_delay)))
                    & " PHC-minus-peer_ns=" & integer'image(to_integer(phc_ns)-gm_ns(now))
                    & " servo_ppb=" & integer'image(to_integer(frequency))
                    & " servo_lock=" & std_logic'image(servo_locked) & " phase=" & std_logic'image(phase_locked)
                    & " fresh=" & std_logic'image(fresh) & " ready=" & std_logic'image(audio_ready);
            end procedure;
            variable start_at, last_sync : time;
            variable edges_before : natural;
        begin
            wait for 1100 us;
            assert linkup = '1' and leader = '1' and locked = '1' and servo_locked = '0' and audio_ready = '0'
                report "self-election must not arm audio" severity failure;
            send_ptp(11,1,0);
            wait for 4 us;
            assert follower = '1' and leader = '0' and parent_id = gm and locked = '0'
                report "independent parent did not win BMC" severity failure;
            report "external parent selected at " & time'image(now);
            sync_pair(1);
            wait for 30 us;
            evidence("after first Sync/Follow_Up, configured=" & std_logic'image(configured));
            assert configured = '1' and phc_sec = 0 and abs(to_integer(phc_ns)-gm_ns(now)) < 1500
                report "Sync did not set PHC near independent source" severity failure;
            -- Keep the acquisition exchange burst inside the MAC-derived controller
            -- slot, after allowing the unchanged 48 kHz NCO phase pull to settle.
            wait for delay_slot*1 ms + 40 us - now;
            for seq in 2 to 15 loop
                start_at := now;
                exchange(seq);
                wait for start_at+cadence-now;
            end loop;
            evidence("after Delay_Req/Resp exchanges");
            assert locked = '1' and follower = '1' and parent_id = gm and phase_locked = '1'
                and audio_ready = '1' and first_arm /= 0 ns and tx_pcm = (tx_pcm'range => '1')
                and abs(to_integer(phc_ns)-gm_ns(now)) < 1000
                and abs(to_integer(signed(measured_delay))-100) < 150 and frequency /= 0
                report "no qualified external follower lock" severity failure;
            report "first qualified PCM arm at " & time'image(first_arm);
            last_sync := last_observation;
            edges_before := audio_edges;
            send_ptp(11,2,0); -- Announce continues; only Sync is absent.
            wait until audio_ready = '0' for timeout;
            wait for 20 ns;
            assert audio_ready = '0' and servo_locked = '0' and locked = '0' and fresh = '0'
                and now-last_sync >= timeout and now-last_sync < timeout+30 ns
                and follower = '1' and linkup = '1' and tx_pcm = (tx_pcm'range => '0')
                and audio_edges-edges_before >= 4
                report "Sync timeout did not invalidate servo and mute without stopping clocks" severity failure;
            evidence("Sync lost, servo invalidated, PCM muted");
            wait until falling_edge(ref_clk);
            send_ptp(8,15,gm_ns(now)); -- Orphan replay of last completed Follow_Up.
            wait for 2 us;
            wait until falling_edge(ref_clk);
            send_ptp(0,16,0,domain => 1);
            wait for 2 us;
            wait until falling_edge(ref_clk);
            send_ptp(8,16,gm_ns(now),domain => 1);
            wait for 2 us;
            assert last_observation = last_sync and fresh = '0' and servo_locked = '0' and audio_ready = '0'
                report "orphan or wrong-domain traffic renewed the session" severity failure;
            exchange(17, false);
            wait for 2 us;
            assert fresh = '1' and servo_locked = '0' and audio_ready = '0'
                report "Sync without a matching Delay_Resp qualified audio" severity failure;
            evidence("Fresh Sync with wrong requester did not reacquire");
            start_at := now;
            for seq in 18 to 20 loop
                exchange(seq);
                wait for 2 us;
                if seq < 20 then
                    assert servo_locked = '0' and audio_ready = '0'
                        report "servo reused pre-outage lock credit" severity failure;
                end if;
            end loop;
            if audio_ready /= '1' then wait until audio_ready = '1' for 45 us; end if;
            wait for 20 ns;
            assert audio_ready = '1' and follower = '1' and parent_id = gm and servo_locked = '1'
                and last_arm > start_at and last_arm-start_at < 160 us and tx_pcm = (tx_pcm'range => '1')
                report "fresh parent did not rearm PCM" severity failure;
            report "PCM rearm after renewed Sync: " & time'image(last_arm-start_at);
            evidence("parent resumed and PCM rearmed");
            report "PASS: external PTP through RMII, Sync timeout, servo reacquisition and qualified rearm";
            finish;
        end process;
    end generate;

    rtp : if rtp_test generate
        process
            variable d : octet;
        begin
            assert software_ptp report "RTP scoreboard requires the observable software PHC" severity failure;
            wait until mac_checked;
            for s in 0 to 1 loop
                for i in 0 to 31 loop
                    case i is
                        when 0 => d := b(s);
                        when 1 => d := x"ef";
                        when 2 => d := x"45";
                        when 3 => d := x"67";
                        when 4 => d := b(s+1);
                        when 5 => d := x"08";
                        when 6 => d := x"30";
                        when 7 to 14 => d := b(8*s+i-7);
                        when 16 => d := x"a1";
                        when 17 => d := x"b2";
                        when 18 => d := x"c3";
                        when 19 => d := b(s+1);
                        when others => d := x"00";
                    end case;
                    wait until falling_edge(clk);
                    tx_cfg_addr <= std_logic_vector(to_unsigned(32*s+i,10));
                    tx_cfg_data <= d;
                    tx_cfg_en <= '1';
                end loop;
            end loop;
            wait until falling_edge(clk);
            tx_cfg_en <= '0';
            for i in 0 to 31 loop
                case i is
                    when 0 to 3 => d := byte_at(rx_ip,i);
                    when 4 => d := x"13";
                    when 5 => d := x"94";
                    when 6 to 13 => d := b(13-i);
                    when 14 => d := x"08";
                    when 15 => d := b(return_delay);
                    when 16 => d := x"30";
                    when others => d := x"00";
                end case;
                wait until falling_edge(clk);
                rx_cfg_addr <= std_logic_vector(to_unsigned(i,10));
                rx_cfg_data <= d;
                rx_cfg_en <= '1';
            end loop;
            wait until falling_edge(clk);
            rx_cfg_en <= '0';
            wait;
        end process;

        process
            variable stamp : natural;
        begin
            wait for 120 us; -- Leave the common startup/mute check undisturbed.
            loop
                wait until falling_edge(audio.fsclk_50);
                stamp := stamp_at_midpoint(wallclock.wallclock_nanoseconds_o)+1;
                if first_capture = 0 then first_capture <= stamp; end if;
                audio_ready <= '1'; -- Bench qualification only, not a PTP lock claim.
                wait until falling_edge(clk);
                if stamp /= missing_capture_stamp then
                    for c in 0 to 15 loop
                        capture(383-24*c downto 360-24*c) <= capture_sample(stamp,c);
                    end loop;
                    capture_valid <= '1';
                end if;
                wait until falling_edge(clk);
                capture_valid <= '0';
            end loop;
        end process;

        process
        begin
            wait until falling_edge(clk) and capture_missing = '1';
            missing_count <= missing_count+1;
        end process;

        process
            variable stamp : natural;
            variable expected : std_logic_vector(playback'range);
        begin
            wait until mac_checked;
            loop
                wait until falling_edge(audio.fsclk_50);
                -- In this free-running PHC profile the scan starts on the
                -- preceding boundary, before the pipelined media index advances.
                stamp := stamp_at_midpoint(wallclock.wallclock_nanoseconds_o)-1;
                wait until rising_edge(clk);
                wait for 1 ns;
                if first_capture /= 0 and stamp >= first_capture then
                    assert play_valid = '1' report "missing PCM snapshot at PHC sample " & integer'image(stamp) severity failure;
                    expected := (others => '0');
                    if (stamp >= return_stamp+return_delay and stamp < return_stamp+return_delay+48)
                        or (stamp >= second_return_stamp+return_delay and stamp < second_return_stamp+return_delay+48) then
                        for c in 0 to 7 loop
                            expected(191-24*c downto 168-24*c) := return_sample(stamp-return_delay,7-c);
                        end loop;
                        return_count <= return_count+1;
                    end if;
                    assert playback = expected report "RX playback mismatch at PHC sample " & integer'image(stamp)
                        & " expected " & to_hstring(expected) & " got " & to_hstring(playback) severity failure;
                end if;
            end loop;
        end process;

        wire_scoreboards : for egress in 0 to boolean'pos(bridge_test) generate
        signal en : std_logic;
        signal dibit : std_logic_vector(1 downto 0);
        signal pairs_checked : natural := 0;
        signal missing_checked : std_logic_vector(1 downto 0) := "00";
        begin
        a_result : if egress = 0 generate
            tx_pairs <= pairs_checked;
            missing_on_wire <= missing_checked;
        else generate
            b_pairs <= pairs_checked;
        end generate;
        en <= tx_en_rmii when egress = 0 else b_tx_en;
        dibit <= txd_rmii when egress = 0 else b_txd;
        process
            type pair is array (0 to 1) of natural;
            variable previous_stamp, previous_seq, count : pair := (others => 0);
            variable raw : bytes(0 to 1529);
            variable p : bytes(0 to body_size-1);
            variable crc : std_logic_vector(31 downto 0);
            variable expected : pcm24;
            variable stream, stamp, seq, off, seed : natural;
            variable n, transit_count, forwarded_returns : natural := 0;
            variable egress_idle : time := 0 ns;
        begin
            wait until mac_checked;
            loop
                if rmii_test then
                    wait until rising_edge(ref_clk) and en = '1';
                    assert now-egress_idle >= 960 ns severity failure;
                    n := 0;
                    while en = '1' loop
                        assert n < 4*raw'length report "oversized egress" severity failure;
                        raw(n/4)(2*(n mod 4)+1 downto 2*(n mod 4)) := dibit;
                        n := n+1;
                        wait until rising_edge(ref_clk);
                    end loop;
                    egress_idle := now;
                    if bridge_test and raw(20)&raw(21) = x"88b5" then
                        if transit_count = 0 then
                            assert n = 4*1526 and raw(0 to 1525) = transit_frame(1-egress,0,1518)
                                report "wrong/truncated full-size transit or ingress loopback" severity failure;
                        else
                            assert egress = 1 and transit_count = 1 and n = 4*72
                                and raw(0 to 71) = transit_frame(0,1,64)
                                report "unexpected/duplicate or overflowed transit" severity failure;
                        end if;
                        transit_count := transit_count+1;
                        report "Transit on PHY " & integer'image(egress) & " frame " & integer'image(transit_count)
                            & " completed at " & time'image(now);
                        next;
                    end if;
                    assert n = 4*wire_size report "wrong RMII RTP frame length" severity failure;
                    if bridge_test and raw(58)&raw(59)&raw(60)&raw(61) = x"9876abcd" then
                        assert forwarded_returns = 0 report "duplicate multicast return" severity failure;
                        if egress = 0 then
                            assert raw(0 to wire_size-1) = peer_frame(return_stamp,16#4401#,false) severity failure;
                        else
                            assert raw(0 to wire_size-1) = peer_frame(second_return_stamp,16#4403#,false) severity failure;
                        end if;
                        forwarded_returns := forwarded_returns+1;
                        next;
                    end if;
                else
                    wait until falling_edge(eth_clk) and mii_tx_en = '1';
                    for i in 0 to wire_size-1 loop
                        assert mii_tx_en = '1' report "short MII RTP at byte " & integer'image(i) severity failure;
                        raw(i)(3 downto 0) := txd(3 downto 0);
                        wait until falling_edge(eth_clk);
                        assert mii_tx_en = '1' report "half-byte MII RTP" severity failure;
                        raw(i)(7 downto 4) := txd(3 downto 0);
                        wait until falling_edge(eth_clk);
                    end loop;
                    assert mii_tx_en = '0' report "extra MII RTP bytes" severity failure;
                end if;
                for i in 0 to 7 loop assert raw(i) = byte_at(prefix,i) severity failure; end loop;
                p := raw(8 to 7+body_size);
                crc := fcs(p);
                for i in 0 to 3 loop
                    assert raw(8+body_size+i) = byte_at(crc,3-i) report "bad RTP Ethernet FCS" severity failure;
                end loop;
                assert p(53) = x"01" or p(53) = x"02" report "unexpected RTP stream" severity failure;
                stream := to_integer(unsigned(p(53)))-1;
                assert std_logic_vector'(p(0)&p(1)&p(2)&p(3)&p(4)&p(5)) = x"01005e4567" & b(stream+1)
                    and p(6)&p(7)&p(8)&p(9)&p(10)&p(11) = x"020000000011"
                    and p(12)&p(13)&p(14)&p(15)&p(16)&p(17) = x"0800450004a8"
                    and p(23) = x"11" and p(26)&p(27)&p(28)&p(29) = tx_ip
                    and std_logic_vector'(p(30)&p(31)&p(32)&p(33)) = x"ef4567" & b(stream+1)
                    and p(34)&p(35)&p(36)&p(37)&p(38)&p(39) = x"138c138c0494"
                    and p(42)&p(43) = x"8061" and p(50)&p(51)&p(52) = x"a1b2c3"
                    report "unexpected Ethernet/IP/UDP/RTP headers" severity failure;
                seed := 16#c0a8# + 16#0111# + 16#ef45# + 16#6700# + stream+1 + 17 + 1172;
                assert checksum(p(14 to 33)) = x"0000" and checksum(p(34 to p'high),seed) = x"0000"
                    and (p(40) /= x"00" or p(41) /= x"00") report "bad RTP IP/UDP checksum" severity failure;
                stamp := to_integer(unsigned(std_logic_vector'(p(46)&p(47)&p(48)&p(49))));
                seq := to_integer(unsigned(std_logic_vector'(p(44)&p(45))));
                assert stamp+48 <= stamp_at_midpoint(wallclock.wallclock_nanoseconds_o)
                    report "TX timestamp precedes completion of capture window" severity failure;
                if count(stream) > 0 then
                    assert stamp = previous_stamp(stream)+48 and seq = (previous_seq(stream)+1) mod 65536
                        report "RTP sequence or timestamp discontinuity" severity failure;
                end if;
                if stream = 1 then
                    assert count(0) = count(1)+1 and stamp = previous_stamp(0)
                        report "A/B capture timestamps differ" severity failure;
                    pairs_checked <= count(1)+1;
                    if bridge_test and stamp >= 192 then
                        assert transit_count = egress+1 report "missing transit frames" severity failure;
                        assert forwarded_returns = 1 report "missing multicast return forwarding" severity failure;
                    end if;
                end if;
                for n in 0 to 47 loop
                    for c in 0 to 7 loop
                        expected := (others => '0');
                        if stamp+n >= first_capture and stamp+n /= missing_capture_stamp then
                            expected := capture_sample(stamp+n,8*stream+c);
                        end if;
                        off := 54+3*(8*n+c);
                        assert p(off)&p(off+1)&p(off+2) = expected
                            report "TX PCM mismatch: sample " & integer'image(stamp+n) & " channel " & integer'image(8*stream+c)
                                & " expected " & to_hstring(expected) & " got " & to_hstring(p(off)&p(off+1)&p(off+2)) severity failure;
                    end loop;
                end loop;
                previous_stamp(stream) := stamp;
                previous_seq(stream) := seq;
                count(stream) := count(stream)+1;
                if stamp <= missing_capture_stamp and missing_capture_stamp < stamp+48 then
                    missing_checked(stream) <= '1';
                end if;
            end loop;
        end process;
        end generate;

        process
        begin
            wait for 6.1 ms; -- Includes one silent frame after the two returns drain.
            assert missing_on_wire = "11" report "missing capture was not checked on both streams" severity failure;
            assert tx_pairs >= 4 and return_count = 96 and missing_count = 1
                report "incomplete RTP run: TX pairs=" & integer'image(tx_pairs)
                    & " RX frames=" & integer'image(return_count) & " missing captures=" & integer'image(missing_count) severity failure;
            if bridge_test then
                assert b_pairs = tx_pairs report "different RTP pair counts on the two PHYs" severity failure;
                assert duplex_seen and contention_seen and local_seen(0) = '1' report "bridge traffic coverage incomplete" severity failure;
                assert bridge_drops = 1 and bridge_bad = 1 report "wrong bridge drop counts" severity failure;
                report "PASS: two-port transit plus AES67, all RTP pairs on both PHYs";
            end if;
            report "PASS: PCM through RTP (RMII=" & boolean'image(rmii_test) & "), " & integer'image(tx_pairs)
                & " TX pairs, 96 x 8 independently injected returns, bad-FCS and missing-frame silence";
            finish;
        end process;
    end generate;
end architecture;
