library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.env.all;

entity tb_s16_board_control is
    generic (wire_enabled : boolean := true; lease_cycles : natural := 0);
end entity;

architecture test of tb_s16_board_control is
    subtype word is std_logic_vector(31 downto 0);
    constant base : natural := 16#01000000#;
    signal clk, reset_n, pa7, ready : std_logic := '0';
    signal card_ready : std_logic := '0';
    signal pa5, pc0, pc1 : std_logic := '1';
    signal pa6, oe, permit, tx_we, rx_we, set_time, jump, nco_valid : std_logic;
    signal tx_addr, rx_addr : std_logic_vector(9 downto 0);
    signal tx_data, rx_data : std_logic_vector(7 downto 0);
    signal sec_in : std_logic_vector(47 downto 0) := x"129a89abcdef";
    signal ns_in : std_logic_vector(29 downto 0) := std_logic_vector(to_unsigned(999_999_990, 30));
    signal sec_out : std_logic_vector(47 downto 0);
    signal ns_out : std_logic_vector(29 downto 0);
    signal freq : signed(19 downto 0);
    signal nco : signed(47 downto 0);
    signal tx_count, rx_count, set_count, jump_count, nco_count : natural := 0;
    signal armed_at : time := 0 ns;
    signal pkt_rx_valid, pkt_rx_last, pkt_rx_ready, pkt_rx_drop : std_logic := '0';
    signal pkt_tx_valid, pkt_tx_last, pkt_tx_port, pkt_tx_ready, pkt_tx_event, event_port : std_logic := '0';
    signal pkt_rx_byte, pkt_tx_byte : std_logic_vector(7 downto 0);
begin
    clk <= not clk after 5 ns;
    dut : entity work.s16_board_control
        generic map (ENABLE_MCU_WIRE => wire_enabled, AUDIO_LEASE_CYCLES => lease_cycles)
        port map (
            sys_clk => clk, reset_n => reset_n, mcu_pa5_i => pa5, mcu_pa7_i => pa7,
            mcu_pc0_i => pc0, mcu_pc1_i => pc1, audio_ready_i => ready,
            card_ready_i => card_ready,
            phc_sec_i => sec_in, phc_ns_i => ns_in, mcu_pa6_o => pa6, mcu_pa6_oe_o => oe,
            tx_cfg_addr_o => tx_addr, rx_cfg_addr_o => rx_addr,
            tx_cfg_data_o => tx_data, rx_cfg_data_o => rx_data,
            tx_cfg_we_o => tx_we, rx_cfg_we_o => rx_we, audio_permit_o => permit,
            phc_set_o => set_time, phc_phase_jump_o => jump, phc_sec_o => sec_out, phc_ns_o => ns_out,
            phc_freq_o => freq, phc_nco_o => nco, phc_nco_valid_o => nco_valid,
            rx_pkt_valid_i => pkt_rx_valid, rx_pkt_last_i => pkt_rx_last, rx_pkt_ready_o => pkt_rx_ready,
            rx_pkt_port_i => '1', rx_pkt_ts_valid_i => '1', rx_pkt_drop_i => pkt_rx_drop,
            rx_pkt_data_i => pkt_rx_byte, rx_pkt_sec_i => sec_in, rx_pkt_ns_i => ns_in,
            tx_pkt_valid_o => pkt_tx_valid, tx_pkt_last_o => pkt_tx_last, tx_pkt_port_o => pkt_tx_port,
            tx_pkt_ready_i => pkt_tx_ready, tx_pkt_data_o => pkt_tx_byte, tx_event_i => pkt_tx_event,
            tx_event_ok_i => '1', tx_event_ts_valid_i => '1', tx_event_port_i => event_port,
            tx_event_sec_i => sec_in, tx_event_ns_i => ns_in
        );

    process (clk)
    begin
        if rising_edge(clk) then
            assert not (tx_we = '1' and rx_we = '1');
            assert not (set_time = '1' and jump = '1');
            if tx_we = '1' then tx_count <= tx_count + 1; end if;
            if rx_we = '1' then rx_count <= rx_count + 1; end if;
            if set_time = '1' then set_count <= set_count + 1; end if;
            if jump = '1' then jump_count <= jump_count + 1; end if;
            if nco_valid = '1' then nco_count <= nco_count + 1; end if;
            if not wire_enabled and reset_n = '1' then
                assert (oe or pa6 or permit or tx_we or rx_we or set_time or jump or nco_valid) = '0'
                    report "default-disabled bridge drove a pin or applied a command" severity failure;
            end if;
        end if;
    end process;

    process (permit)
    begin
        if rising_edge(permit) then armed_at <= now; end if;
    end process;

    process
        procedure send_bit(constant bit_out : std_logic; constant reading : boolean;
                           variable bit_in : out std_logic) is
        begin
            pa7 <= bit_out;
            wait for 43 ns;
            pa5 <= '0';
            wait for 53 ns;
            pa5 <= '1';
            wait for 2 ns; -- sample just after the external edge, not after the CDC latency
            assert (oe = '1') = (reading and wire_enabled) report "PA6 OE in wrong phase" severity failure;
            bit_in := pa6;
            wait for 51 ns;
        end procedure;

        procedure phase(constant bits : std_logic_vector; constant reading : boolean;
                        variable result : out word; constant pll_select : boolean := false) is
            variable received : std_logic;
        begin
            pc0 <= '0';
            if pll_select then pc1 <= '0'; end if;
            wait for 67 ns;
            result := (others => '0');
            for i in bits'range loop
                send_bit(bits(i), reading, received);
                result := result(30 downto 0) & received;
            end loop;
            pc0 <= '1';
            wait for 2 ns;
            assert oe = '0' report "PA6 remained driven after deselect" severity failure;
            wait for 61 ns;
            pc1 <= '1';
            wait for 43 ns;
        end procedure;

        procedure write_reg(constant address : natural; constant value : word) is
            variable discard : word;
        begin
            phase('1' & '0' & std_logic_vector(to_unsigned(address, 31)), false, discard);
            phase('0' & value, false, discard);
        end procedure;

        procedure expect_read(constant address : natural; constant expected : word) is
            variable response : word;
        begin
            phase('1' & '1' & std_logic_vector(to_unsigned(address, 31)), false, response);
            phase(std_logic_vector(to_unsigned(0, 33)), true, response);
            assert response = expected report "unexpected reply at " & to_hstring(to_unsigned(address, 32)) &
                ": " & to_hstring(response) & " expected " & to_hstring(expected) severity failure;
        end procedure;

        procedure inject_rx(constant count : positive) is
        begin
            pkt_rx_valid <= '1';
            for i in 0 to count-1 loop
                pkt_rx_byte <= std_logic_vector(to_unsigned((i + 16#88#) mod 256, 8));
                if i = count-1 then pkt_rx_last <= '1'; end if;
                wait until rising_edge(clk);
                assert pkt_rx_ready = '1' severity failure;
            end loop;
            pkt_rx_valid <= '0';
            pkt_rx_last <= '0';
            wait for 1 ns;
        end procedure;

        procedure egress(constant target, result_port : std_logic) is
        begin
            for i in 0 to 13 loop
                if pkt_tx_valid /= '1' then wait until pkt_tx_valid = '1' for 10 us; end if;
                assert pkt_tx_valid = '1' and pkt_tx_port = target severity failure;
                assert (pkt_tx_last = '1') = (i = 13) severity failure;
                wait for 44 ns; -- Data/last must survive backpressure.
                assert pkt_tx_byte = std_logic_vector(to_unsigned(16#f0# + i, 8)) severity failure;
                pkt_tx_ready <= '1';
                wait until rising_edge(clk);
                pkt_tx_ready <= '0';
                wait for 1 ns;
            end loop;
            -- Queue transmission is not itself a terminal event.
            expect_read(base+17, x"00000008");
            event_port <= result_port;
            pkt_tx_event <= '1';
            wait until rising_edge(clk);
            pkt_tx_event <= '0';
        end procedure;

        variable discard : word;
    begin
        wait for 37 ns;
        reset_n <= '1';
        wait for 61 ns;
        assert permit = '0' and oe = '0';
        if not wire_enabled then
            ready <= '1';
            write_reg(base + 2, x"0002a55c");
            write_reg(base + 4, x"00000001");
            write_reg(base + 8, x"00000001");
            expect_read(base, x"00000000");
            expect_read(base + 16, x"00000000");
            assert pkt_rx_ready = '0' and pkt_tx_valid = '0' severity failure;
            report "PASS: default-disabled bridge ignores MCU wire";
            finish;
        end if;

        expect_read(16#10#, x"80030002");
        write_reg(16#0e#, x"00000000");
        write_reg(16#0b#, x"00000002");
        phase(x"9e8655aa", false, discard, pll_select => true);
        expect_read(16#10#, x"80030002");
        expect_read(16#0f#, x"0000000c");
        expect_read(16#20098#, x"00000000");
        write_reg(16#20090#, x"00000461");
        write_reg(16#30090#, x"00000461");
        expect_read(base, x"53313601");
        expect_read(base + 1, x"00000000");
        write_reg(base + 14, x"48413031"); -- Cannot assert readiness by writing the marker.
        expect_read(base + 14, x"00000000");
        card_ready <= '1';
        write_reg(base + 14, x"00000000");
        expect_read(base + 14, x"48413031");
        card_ready <= '0';
        expect_read(base + 14, x"00000000");
        assert tx_count = 0 and rx_count = 0 and permit = '0';

        -- An orphan, a short phase, an extra clock, and an interrupted frame do not commit.
        phase('0' & x"0002a55c", false, discard);
        phase('1' & '0' & std_logic_vector(to_unsigned(base + 2, 31)), false, discard);
        phase(x"0002a55c", false, discard);
        phase('1' & '0' & std_logic_vector(to_unsigned(base + 2, 31)), false, discard);
        phase("00" & x"0002a55c", false, discard);
        phase('1' & '0' & std_logic_vector(to_unsigned(base + 2, 31)), false, discard);
        phase('0' & x"0002a55c", false, discard, pll_select => true);
        phase('0' & x"0002a55c", false, discard);
        assert tx_count = 0 and rx_count = 0 severity failure;
        write_reg(base + 2, x"0002a55c");
        write_reg(base + 3, x"00017eb1");
        assert tx_count = 1 and rx_count = 1 and tx_addr = "1010100101" and tx_data = x"5c" and
            rx_addr = "0101111110" and rx_data = x"b1" severity failure;

        write_reg(base + 4, x"00000001"); -- Rejected while not ready; must never arm later.
        phase('1' & '1' & std_logic_vector(to_unsigned(base + 1, 31)), false, discard);
        -- Ready changes after command close, then drops while the captured reply shifts out.
        ready <= '1', '0' after 100 ns;
        phase(std_logic_vector(to_unsigned(0, 33)), true, discard);
        assert discard = x"00000001" report "status not sampled at read data-phase start" severity failure;
        ready <= '1';
        expect_read(base + 1, x"00000001");
        write_reg(base + 4, x"00000001");
        expect_read(base + 1, x"00000007");
        assert permit = '1' severity failure;
        wait until permit = '0' for 20 us;
        if lease_cycles = 0 then
            assert permit = '1' report "idle control bus revoked persistent audio" severity failure;
        else
            assert permit = '0' and now - armed_at = lease_cycles * 10 ns
                report "lease length was not exact" severity failure;
        end if;
        write_reg(base + 4, x"00000001");
        write_reg(base + 4, x"00000001"); -- Refresh before expiry.
        wait for 6 us;
        assert permit = '1' severity failure;
        wait until falling_edge(clk);
        ready <= '0';
        wait for 1 ns;
        assert permit = '0' report "readiness loss waited for a clock to mute" severity failure;
        wait for 29 ns;
        ready <= '1';
        wait for 30 ns;
        assert permit = '0' report "readiness loss did not revoke lease" severity failure;
        write_reg(base + 4, x"00000001");
        write_reg(base + 4, x"00000000");
        assert permit = '0' report "explicit revoke failed" severity failure;

        write_reg(base + 5, x"76543210");
        write_reg(base + 6, x"0000b26d");
        write_reg(base + 7, x"12345678");
        assert set_count = 0 and jump_count = 0;
        write_reg(base + 8, x"00000001");
        assert set_count = 1 and sec_out = x"b26d76543210" and
            ns_out = std_logic_vector(to_unsigned(16#12345678#, 30)) severity failure;
        write_reg(base + 7, x"3ffffffd"); -- -3 ns as two's complement.
        write_reg(base + 8, x"00000001"); -- Invalid as an absolute ns value.
        write_reg(base + 8, x"00000002");
        assert set_count = 1 and jump_count = 1 and signed(ns_out) = -3 severity failure;
        write_reg(base + 8, x"00000004");
        sec_in <= x"129a89abcdf0";
        ns_in <= (others => '0');
        -- The same low address bits or opcode bits must not replace the held time.
        write_reg(base + 40, x"00000004");
        write_reg(base + 8, x"80000004");
        expect_read(base + 5, x"89abcdef");
        expect_read(base + 6, x"0000129a");
        expect_read(base + 7, x"3b9ac9f6");
        write_reg(base + 8, x"00000004");
        expect_read(base + 5, x"89abcdf0");
        expect_read(base + 7, x"00000000");
        write_reg(base + 9, x"000fff9d");
        write_reg(base + 10, x"76543210");
        write_reg(base + 11, x"000080ab");
        assert freq = -99 and nco_count = 0 and nco = 0 severity failure;
        write_reg(base + 12, x"00000001");
        assert nco_count = 1 and std_logic_vector(nco) = x"80ab76543210" severity failure;

        expect_read(base+16, x"504b5401");
        sec_in <= x"0002deadbeef";
        ns_in <= std_logic_vector(to_unsigned(123, 30));
        inject_rx(1518);
        assert pkt_rx_ready = '0' severity failure;
        sec_in <= x"000310abcdef";
        ns_in <= std_logic_vector(to_unsigned(456, 30));
        pkt_rx_drop <= '1';
        wait until rising_edge(clk);
        pkt_rx_drop <= '0';
        expect_read(base+17, x"00000107");
        expect_read(base+18, x"000005ee");
        write_reg(base+19, x"000005ed");
        expect_read(base+20, x"00000075");
        write_reg(base+19, x"80000000");
        expect_read(base+20, x"00000000");
        expect_read(base+21, x"deadbeef");
        expect_read(base+22, x"00000002");
        expect_read(base+23, x"0000007b");
        write_reg(base+24, x"00000001");
        write_reg(base+17, x"00000001");
        inject_rx(1519);
        expect_read(base+17, x"00000004");
        write_reg(base+17, x"00000001");
        inject_rx(13);
        expect_read(base+17, x"00000004");
        write_reg(base+17, x"00000001");
        ns_in <= std_logic_vector(to_unsigned(1_000_000_000, 30));
        inject_rx(14);
        expect_read(base+17, x"00000101"); -- A frame can be valid without a timestamp.
        expect_read(base+23, x"00000000");
        write_reg(base+24, x"00000001");
        ns_in <= std_logic_vector(to_unsigned(456, 30));

        write_reg(base+26, x"00000001"); -- No frame staged.
        expect_read(base+17, x"00000080");
        write_reg(base+17, x"00000002");
        write_reg(base+57, x"000000ee"); -- Same low address bits as append.
        for i in 0 to 13 loop
            write_reg(base+25, std_logic_vector(to_unsigned(16#f0# + i, 32)));
        end loop;
        write_reg(base+58, x"00000002"); -- Must not clear the staged length.
        write_reg(base+26, x"80000002"); -- Invalid clear opcode.
        expect_read(base+17, x"00000080");
        write_reg(base+17, x"00000002");
        write_reg(base+26, x"00000101");
        egress('1', '1');
        sec_in <= x"000000000000";
        ns_in <= (others => '0');
        expect_read(base+17, x"00000270");
        expect_read(base+27, x"10abcdef");
        expect_read(base+28, x"00000003");
        expect_read(base+29, x"000001c8");
        write_reg(base+25, x"00000011"); -- Must not overwrite held completion.
        expect_read(base+17, x"000002f0");
        write_reg(base+26, x"00000004");
        write_reg(base+17, x"00000002");
        for i in 0 to 13 loop
            write_reg(base+25, std_logic_vector(to_unsigned(16#f0# + i, 32)));
        end loop;
        write_reg(base+26, x"00000001");
        egress('0', '1'); -- Wrong physical port invalidates both ok and timestamp.
        expect_read(base+17, x"00000210");
        expect_read(base+29, x"00000000");
        write_reg(base+26, x"00000004");
        for i in 1 to 1519 loop
            write_reg(base+25, x"00000066");
        end loop;
        write_reg(base+17, x"00000002"); -- Clearing the flag must not unpoison staging.
        write_reg(base+26, x"00000001");
        expect_read(base+17, x"00000080");
        assert pkt_tx_valid = '0' severity failure;
        write_reg(base+26, x"00000002");
        write_reg(base+17, x"00000002");
        for i in 0 to 13 loop
            write_reg(base+25, std_logic_vector(to_unsigned(16#f0# + i, 32)));
        end loop;
        write_reg(base+26, x"00000001");
        egress('0', '0');
        expect_read(base+17, x"00000070");
        write_reg(base+26, x"00000004");
        report "PASS: packet ABI over 33-clock GPIO, bounded RX, backpressure, and held port/timestamp matching";

        write_reg(base + 4, x"00000001");
        phase('1' & '1' & std_logic_vector(to_unsigned(base, 31)), false, discard);
        pc0 <= '0';
        wait for 69 ns;
        assert oe = '1' and permit = '1' severity failure;
        reset_n <= '0';
        wait for 2 ns;
        assert oe = '0' and permit = '0' and freq = 0 and nco = 0 severity failure;
        report "PASS: external pins, stock subset, framing rejection, TX/RX strobes, lease, PHC and reset";
        finish;
    end process;
end architecture;
