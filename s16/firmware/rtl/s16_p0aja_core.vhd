library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.audioclks_pkg.all;
use work.s16_endpoint_profile.all;
use work.wallclock_signals_pkg.all;

-- Pin-facing logic below the device-specific clock primitives. No host PCM,
-- stream-configuration or PHC register buses leave the board top.
entity s16_p0aja_core is
    generic (
        ENABLE_MCU_WIRE : boolean := false;
        ENABLE_UNDISCIPLINED_AUDIO : boolean := false;
        PHY_RESET_CYCLES : positive := 1_500_000;
        AUDIO_LEASE_CYCLES : natural := 0; -- optional bring-up watchdog
        LOCAL_MAC : std_logic_vector(47 downto 0) := x"020000000011";
        LOCAL_IP : std_logic_vector(31 downto 0) := x"c0a80111";
        ENABLE_CS2000_PROBE : boolean := false;
        CARD_PADS_OWNED : boolean := false
    );
    port (
        sys_clk, ref_clk, clocks_ok : in std_logic;
        a_crs_dv, a_rx_er, b_crs_dv, b_rx_er : in std_logic;
        a_rxd, b_rxd : in std_logic_vector(1 downto 0);
        a_tx_en, b_tx_en, phy_reset_n : out std_logic;
        a_txd, b_txd : out std_logic_vector(1 downto 0);
        mcu_pa5_i, mcu_pa7_i, mcu_pc0_i, mcu_pc1_i : in std_logic;
        mcu_pa6_o, mcu_pa6_oe_o : out std_logic;
        adc_data : in std_logic_vector(1 downto 0);
        converter_bclk, converter_fsync, dac_data : out std_logic;
        pll_return_i : in std_logic := '0';
        pll_ref_o, pll_cs_n_o, pll_sck_o, pll_din_o : out std_logic;
        card_ready_o : out std_logic
    );
end entity;

architecture rtl of s16_p0aja_core is
    signal ref_release, sys_release : std_logic_vector(1 downto 0) := "00";
    attribute ASYNC_REG : string;
    attribute ASYNC_REG of ref_release, sys_release : signal is "TRUE";
    signal phy_wait : natural range 0 to PHY_RESET_CYCLES-1;
    signal net_reset_n, reset_n : std_logic := '0';
    signal mii_clk, mii_tx_en, mii_rx_dv, mii_rx_er : std_logic;
    signal a_en_rise : std_logic;
    signal a_data_rise : std_logic_vector(1 downto 0);
    signal mii_tx : std_logic_vector(7 downto 0);
    signal mii_rx : std_logic_vector(3 downto 0);
    signal audio : t_audio_clocks;
    signal pump : t_vcxo_pump;
    signal pll_512fs : std_logic := '0';
    signal probe_status : std_logic_vector(31 downto 0);
    signal selected : t_audio_clocks_selected;
    signal pad_fsync, pad_high, early_fall : std_logic := '0';
    signal bit_history : std_logic_vector(8 downto 0) := (others => '1');
    signal serial_fs, pin_fs : std_logic_vector(4 downto 0) := (others => '0');
    signal wallclock : t_wallclock_signals := WALLCLOCK_SIGNALS_UNDRIVEN;
    signal tx_addr, rx_addr : std_logic_vector(9 downto 0);
    signal tx_data, rx_data : std_logic_vector(7 downto 0);
    signal tx_we, rx_we, profile_ready, permit, armed, prev_half : std_logic;
    signal tx_pcm, capture_pcm : std_logic_vector(383 downto 0);
    signal rx_pcm, playback_pcm : std_logic_vector(191 downto 0);
    signal rx_mute : std_logic_vector(7 downto 0);
    signal capture_valid : std_logic;
    signal rx_sfd : std_logic_vector(0 to 1);
    signal rx_stamps : std_logic_vector(157 downto 0);
    signal bridge_stamp, rx_stamp, tx_stamp, event_stamp : std_logic_vector(78 downto 0);
    signal bridge_port, cpu_req, cpu_port, cpu_en, cpu_grant, tx_sfd : std_logic;
    signal bridge_length : natural range 0 to 1522;
    signal bridge_overflow : std_logic_vector(0 to 2);
    signal cpu_data : std_logic_vector(3 downto 0);
    signal pkt_rx_valid, pkt_rx_last, pkt_rx_ready, pkt_rx_port, pkt_rx_drop : std_logic;
    signal pkt_tx_valid, pkt_tx_last, pkt_tx_ready, pkt_tx_port, tx_event, event_port : std_logic;
    signal pkt_rx_data, pkt_tx_data : std_logic_vector(7 downto 0);
begin
    process(ref_clk, clocks_ok)
    begin
        if clocks_ok /= '1' then ref_release <= "00";
        elsif rising_edge(ref_clk) then ref_release <= ref_release(0) & '1';
        end if;
    end process;
    process(ref_clk, ref_release(1))
    begin
        if ref_release(1) = '0' then
            phy_wait <= 0;
            net_reset_n <= '0';
        elsif rising_edge(ref_clk) then
            if phy_wait = PHY_RESET_CYCLES-1 then net_reset_n <= '1';
            else phy_wait <= phy_wait+1; end if;
        end if;
    end process;
    phy_reset_n <= net_reset_n;
    process(sys_clk, net_reset_n)
    begin
        if net_reset_n = '0' then sys_release <= "00";
        elsif rising_edge(sys_clk) then sys_release <= sys_release(0) & '1';
        end if;
    end process;
    reset_n <= sys_release(1);
    card_ready_o <= reset_n when CARD_PADS_OWNED else '0';

    -- This is a lab permit, not PTP follower readiness or measured PHY link.
    profile_ready <= reset_n when ENABLE_UNDISCIPLINED_AUDIO and not ENABLE_CS2000_PROBE else '0';

    probe : if ENABLE_CS2000_PROBE generate
        -- CS2000-CP DS761F3 sections 5.7, 6.1 and 8. Hybrid mode, ratio 0
        -- 12.20 = 2, 16 MHz XTI /2. Freeze before changing the ratio;
        -- AUX is the chip's lock indicator, not an FPGA audio-enable input.
        type writes is array (natural range <>) of std_logic_vector(23 downto 0);
        constant init : writes := (x"9e0509", x"9e1708", x"9e1608", x"9e1e00",
            x"9e0401", x"9e0600", x"9e0720", x"9e0800", x"9e0900", x"9e0307",
            x"9e0200", x"9e0501");
        signal word : natural range 0 to init'length := 0;
        signal gap : natural range 0 to 2 := 2;
        signal tick : unsigned(5 downto 0) := (others => '0');
        signal spi_step, spi_start, spi_done, spi_clk, mode_clk : std_logic;
        signal spi_word : std_logic_vector(23 downto 0);
        signal window : unsigned(11 downto 0) := (others => '0');
        signal count, measured : unsigned(11 downto 0) := (others => '0');
        signal prev_mclk, have_window : std_logic := '0';
    begin
        pll_ref_o <= pump.pll_ref;
        spi_step <= '1' when tick = 63 else '0';
        spi_start <= '1' when gap = 0 and word < init'length else '0';
        spi_word <= init(word) when word < init'length else (others => '0');
        pll_sck_o <= mode_clk or spi_clk;
        spi : entity work.spi_tx
            port map (
                clk => sys_clk, reset_n => reset_n, step => spi_step, i_start => spi_start,
                i_address => spi_word(23 downto 16), i_map => spi_word(15 downto 8), i_data => spi_word(7 downto 0),
                o_ncs => pll_cs_n_o, o_cclk => spi_clk, o_cdata => pll_din_o, o_done => spi_done
            );
        -- IC4 CLK_OUT is 1024 Fs; the endpoint expects a 512 Fs return.
        process(pll_return_i) begin
            if rising_edge(pll_return_i) then pll_512fs <= not pll_512fs; end if;
        end process;
        process(sys_clk, reset_n)
            variable edges : unsigned(count'range);
        begin
            if reset_n = '0' then
                tick <= (others => '0'); gap <= 2; word <= 0; mode_clk <= '0';
                window <= (others => '0'); count <= (others => '0'); measured <= (others => '0');
                prev_mclk <= '0'; have_window <= '0';
            elsif rising_edge(sys_clk) then
                if word < init'length then
                    tick <= tick+1;
                    if spi_done = '1' then
                        word <= word+1;
                        gap <= 2;
                    elsif spi_step = '1' and gap /= 0 then
                        -- Select SPI mode with one CCLK pulse before the first write.
                        if word = 0 and gap = 2 then mode_clk <= '1';
                        else mode_clk <= '0'; end if;
                        gap <= gap-1;
                    end if;
                end if;
                -- Observe the endpoint's synchronized MCLK, not the NCO
                -- reference. Counting edges cannot establish physical lock.
                prev_mclk <= audio.mclk;
                edges := count;
                if prev_mclk = '0' and audio.mclk = '1' then edges := edges+1; end if;
                window <= window+1;
                if window = 4095 then
                    measured <= edges; have_window <= '1'; count <= (others => '0');
                else count <= edges; end if;
            end if;
        end process;
        probe_status <= '1' & have_window & '1' & (28 downto 12 => '0') & std_logic_vector(measured) when word = init'length else
                        '1' & have_window & '0' & (28 downto 12 => '0') & std_logic_vector(measured);
    else generate
        probe_status <= (others => '0');
        pll_ref_o <= '0'; pll_cs_n_o <= '1'; pll_sck_o <= '0'; pll_din_o <= '0';
    end generate;
    process(sys_clk, reset_n)
    begin
        if reset_n = '0' then
            prev_half <= '0';
            armed <= '0';
        elsif rising_edge(sys_clk) then
            prev_half <= audio.fsclk_50;
            if permit /= '1' then armed <= '0';
            elsif prev_half = '1' and audio.fsclk_50 = '0' then armed <= '1';
            end if;
        end if;
    end process;

    control : entity work.s16_board_control
        generic map (ENABLE_MCU_WIRE, AUDIO_LEASE_CYCLES)
        port map (
            sys_clk => sys_clk, reset_n => reset_n,
            mcu_pa5_i => mcu_pa5_i, mcu_pa7_i => mcu_pa7_i,
            mcu_pc0_i => mcu_pc0_i, mcu_pc1_i => mcu_pc1_i,
            mcu_pa6_o => mcu_pa6_o, mcu_pa6_oe_o => mcu_pa6_oe_o,
            audio_ready_i => profile_ready, audio_permit_o => permit, pll_probe_i => probe_status,
            card_ready_i => card_ready_o,
            phc_sec_i => std_logic_vector(wallclock.wallclock_seconds_o),
            phc_ns_i => std_logic_vector(wallclock.wallclock_nanoseconds_o),
            tx_cfg_addr_o => tx_addr, tx_cfg_data_o => tx_data, tx_cfg_we_o => tx_we,
            rx_cfg_addr_o => rx_addr, rx_cfg_data_o => rx_data, rx_cfg_we_o => rx_we,
            phc_set_o => wallclock.wallclock_set_i, phc_phase_jump_o => wallclock.wallclock_do_phasejump_i,
            phc_sec_o => wallclock.wallclock_seconds_i, phc_ns_o => wallclock.wallclock_nanoseconds_i,
            phc_freq_o => wallclock.freq_correction_ppb_i, phc_nco_o => wallclock.nco_ppb_adj_i,
            phc_nco_valid_o => wallclock.nco_ppb_adj_valid_i,
            rx_pkt_valid_i => pkt_rx_valid, rx_pkt_last_i => pkt_rx_last, rx_pkt_ready_o => pkt_rx_ready,
            rx_pkt_data_i => pkt_rx_data, rx_pkt_port_i => pkt_rx_port, rx_pkt_drop_i => pkt_rx_drop,
            rx_pkt_ts_valid_i => rx_stamp(78), rx_pkt_sec_i => rx_stamp(77 downto 30), rx_pkt_ns_i => rx_stamp(29 downto 0),
            tx_pkt_valid_o => pkt_tx_valid, tx_pkt_last_o => pkt_tx_last, tx_pkt_ready_i => pkt_tx_ready,
            tx_pkt_data_o => pkt_tx_data, tx_pkt_port_o => pkt_tx_port, tx_event_i => tx_event,
            tx_event_ok_i => event_stamp(78), tx_event_ts_valid_i => event_stamp(78), tx_event_port_i => event_port,
            tx_event_sec_i => event_stamp(77 downto 30), tx_event_ns_i => event_stamp(29 downto 0)
        );

    -- Preserve the MII nibble order. Present each serialized Port A dibit
    -- halfway before the PHY samples it; timestamp logic sees the pad enable.
    process(ref_clk, net_reset_n)
    begin
        if net_reset_n = '0' then a_tx_en <= '0'; a_txd <= "00";
        elsif falling_edge(ref_clk) then a_tx_en <= a_en_rise; a_txd <= a_data_rise;
        end if;
    end process;
    bridge : entity work.s16_ethernet_bridge
        generic map (LOCAL_MAC => LOCAL_MAC)
        port map (ref_clk, net_reset_n, a_crs_dv, a_rx_er, b_crs_dv, b_rx_er,
                  a_rxd, b_rxd, a_en_rise, b_tx_en, a_data_rise, b_txd,
                  mii_clk, mii_tx_en, mii_tx(3 downto 0), mii_rx_dv, mii_rx_er, mii_rx, bridge_overflow, open,
                  rx_sfd, rx_stamps, bridge_stamp, bridge_port, bridge_length,
                  cpu_req, cpu_port, cpu_en, cpu_data, cpu_grant);

    cpu_packets : if ENABLE_MCU_WIRE generate
        receive_time : for p in 0 to 1 generate
            ticks : entity work.s16_sfd_time
                port map (sys_clk, reset_n, ref_clk, net_reset_n, rx_sfd(p),
                          wallclock.wallclock_seconds_o, wallclock.wallclock_nanoseconds_o,
                          rx_stamps(79*p+78 downto 79*p));
        end generate;
        transmit_time : entity work.s16_sfd_time
            port map (sys_clk, reset_n, ref_clk, net_reset_n, tx_sfd,
                      wallclock.wallclock_seconds_o, wallclock.wallclock_nanoseconds_o, tx_stamp);
        packet_wire : entity work.s16_packet_wire
            port map (sys_clk, reset_n, ref_clk, mii_clk, net_reset_n,
                      mii_rx_dv, mii_rx, bridge_length, bridge_port, bridge_overflow(0) or bridge_overflow(1), bridge_stamp,
                      cpu_req, cpu_port, cpu_en, cpu_data, cpu_grant, a_tx_en, b_tx_en, tx_sfd, tx_stamp,
                      pkt_rx_valid, pkt_rx_last, pkt_rx_ready, pkt_rx_data, pkt_rx_port, pkt_rx_drop, rx_stamp,
                      pkt_tx_valid, pkt_tx_last, pkt_tx_ready, pkt_tx_data, pkt_tx_port, tx_event, event_port, event_stamp);
    else generate
        rx_stamps <= (others => '0');
        cpu_req <= '0'; cpu_port <= '0'; cpu_en <= '0'; cpu_data <= x"0";
        pkt_rx_valid <= '0'; pkt_rx_last <= '0'; pkt_rx_port <= '0'; pkt_rx_drop <= '0';
        pkt_rx_data <= x"00"; rx_stamp <= (others => '0');
        pkt_tx_ready <= '0'; tx_event <= '0'; event_port <= '0'; event_stamp <= (others => '0');
    end generate;

    endpoint : entity work.aes67_top
        generic map (syscfg => endpoint_config(true, cs2000 => ENABLE_CS2000_PROBE))
        port map (
            sys_clk_125MHz_i => sys_clk, enet_clk_i => mii_clk, clk_mcu_i => sys_clk, rst_n => reset_n,
            phy_mii_rx_clk_in => mii_clk, phy_mii_tx_clk_in => mii_clk,
            phy_mii_tx_data_in => "0000", phy_mii_rx_data_in => "0000", phy_mii_tx_en_i => '0', phy_mii_rx_en_i => '0',
            mii_rx_clock_i => mii_clk, mii_tx_clock_i => mii_clk,
            mii_rx_err_i => mii_rx_er, mii_rx_dv_i => mii_rx_dv, mii_rxd_i => "0000" & mii_rx,
            mii_tx_en_o => mii_tx_en, mii_txd_o => mii_tx, enet_mdio => open,
            eth_tx_en_mcu_i => '0', eth_tx_data_mcu_i => x"00", eth_tx_allow_req_mcu_i => '0',
            pll_512fs_i => '0', vcxo_clk_i => pll_512fs, vcxo_pump_o => pump,
            audioclocks_o => audio, selected_audio_clock_o => selected,
            mac_address_i => LOCAL_MAC, ip_address_i => LOCAL_IP,
            ptp_announce_interval_i => x"01", ptp_clock_accuracy_i => x"fe", ptp_clock_class_i => x"ff",
            ptp_gm_prioone_i => x"ff", ptp_gm_priotwo_i => x"ff",
            ptp_log_message_interval_i => x"00", ptp_time_source_i => x"a0",
            ppb_meter_start_i => '0', audio_meter_clear_i => '0',
            audio_tx_cfg_wr_en_i => tx_we, audio_tx_cfg_wr_data_i => tx_data, audio_tx_cfg_wr_addr_i => tx_addr,
            audio_rx_cfg_wr_en_i => rx_we, audio_rx_cfg_wr_data_i => rx_data, audio_rx_cfg_wr_addr_i => rx_addr,
            tdm_in => "0", tx_sample_register => tx_pcm, rx_sample_register => rx_pcm,
            rx_mute_channels_o => rx_mute, mac_resetn_i => reset_n, wallclock_signals => wallclock
        );

    -- Delay the 256 Fs rising edge by 50 ns. Its next raw rise (80 or
    -- 90 ns later) then arrives BEFORE the midpoint of the delayed cell.
    -- End the pad pulse 10 or 5 ns after that raw rise respectively:
    --   80 + 10 - 50 = 40 ns high; 90 + 5 - 50 = 45 ns high.
    -- Both rising edges and serializer strobes have the same fixed delay,
    -- so the ADC still samples exactly one SYS tick after the pad rises.
    process(sys_clk, reset_n)
    begin
        if reset_n = '0' then
            bit_history <= (others => '1'); pad_high <= '0';
        elsif rising_edge(sys_clk) then
            bit_history <= bit_history(7 downto 0) & audio.clk_256fs.bclk;
            if bit_history(3) = '1' and bit_history(4) = '0' then pad_high <= '1';
            elsif audio.clk_256fs.bclk = '1' and bit_history(0) = '0' then pad_high <= '0';
            end if;
        end if;
    end process;
    process(sys_clk, reset_n)
    begin
        if reset_n = '0' then early_fall <= '0';
        elsif falling_edge(sys_clk) then
            -- At a raw rise, tap 8 sampled the level just before t-80 ns:
            -- high for a 90 ns cell, low for an 80 ns cell. Release this
            -- mask only after pad_high has gone low on the next SYS rise.
            early_fall <= audio.clk_256fs.bclk and not bit_history(0) and bit_history(8);
        end if;
    end process;
    converter_bclk <= pad_high and not early_fall;
    converter_fsync <= pin_fs(4);
    -- The lookahead LRCK is high while ordinary I2S LRCK is low only at
    -- count 509 (low BCLK before the early sync sample at 510). Register
    -- that level after falling BCLK, and clear it at the next fall (511).
    -- The serializers and the RTP/PCM interface retain their original clocks.
    process(sys_clk)
    begin
        if rising_edge(sys_clk) then
            pin_fs <= pin_fs(3 downto 0) & pad_fsync;
            serial_fs <= serial_fs(3 downto 0) & audio.clk_256fs.fsclk_i2s_tdm;
            if bit_history(0) = '1' and audio.clk_256fs.bclk = '0' then
                pad_fsync <= audio.clk_256fs.fsclk_i2s_50_dac and not audio.clk_256fs.fsclk_i2s_50;
            end if;
        end if;
    end process;
    serial : entity work.s16_converter_tdm
        port map (sys_clk, reset_n, armed and permit, bit_history(4),
                  serial_fs(4), adc_data, dac_data,
                  capture_pcm, capture_valid, playback_pcm);

    pcm : entity work.s16_aes67_pcm
        port map (sys_clk, reset_n, armed and permit, selected.fsclk_tdm, audio.fsclk_50,
                  capture_valid, capture_pcm, playback_pcm, open, open, tx_pcm, rx_pcm, rx_mute);
end architecture;
