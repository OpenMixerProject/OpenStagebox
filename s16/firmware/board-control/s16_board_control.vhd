library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity s16_board_control is
    generic (ENABLE_MCU_WIRE : boolean := false; AUDIO_LEASE_CYCLES : natural := 0);
    port (
        sys_clk, reset_n, mcu_pa5_i, mcu_pa7_i, mcu_pc0_i, mcu_pc1_i, audio_ready_i : in std_logic;
        phc_sec_i : in std_logic_vector(47 downto 0);
        phc_ns_i : in std_logic_vector(29 downto 0);
        mcu_pa6_o, mcu_pa6_oe_o : out std_logic;
        tx_cfg_addr_o, rx_cfg_addr_o : out std_logic_vector(9 downto 0);
        tx_cfg_data_o, rx_cfg_data_o : out std_logic_vector(7 downto 0);
        tx_cfg_we_o, rx_cfg_we_o, audio_permit_o, phc_set_o, phc_phase_jump_o : out std_logic;
        phc_sec_o : out std_logic_vector(47 downto 0);
        phc_ns_o : out std_logic_vector(29 downto 0);
        phc_freq_o : out signed(19 downto 0);
        phc_nco_o : out signed(47 downto 0);
        phc_nco_valid_o : out std_logic;
        rx_pkt_valid_i, rx_pkt_last_i, rx_pkt_port_i, rx_pkt_ts_valid_i, rx_pkt_drop_i : in std_logic := '0';
        rx_pkt_data_i : in std_logic_vector(7 downto 0) := (others => '0');
        rx_pkt_sec_i : in std_logic_vector(47 downto 0) := (others => '0');
        rx_pkt_ns_i : in std_logic_vector(29 downto 0) := (others => '0');
        rx_pkt_ready_o : out std_logic;
        tx_pkt_valid_o, tx_pkt_last_o, tx_pkt_port_o : out std_logic;
        tx_pkt_data_o : out std_logic_vector(7 downto 0);
        tx_pkt_ready_i, tx_event_i, tx_event_ok_i, tx_event_ts_valid_i, tx_event_port_i : in std_logic := '0';
        tx_event_sec_i : in std_logic_vector(47 downto 0) := (others => '0');
        tx_event_ns_i : in std_logic_vector(29 downto 0) := (others => '0');
        pll_probe_i : in std_logic_vector(31 downto 0) := (others => '0');
        card_ready_i : in std_logic := '0'
    );
end entity;

architecture rtl of s16_board_control is
    constant EXT : natural := 16#01000000#;
    subtype word is std_logic_vector(31 downto 0);
    signal pins_meta, pins : std_logic_vector(3 downto 0);
    attribute ASYNC_REG : string;
    attribute ASYNC_REG of pins_meta, pins : signal is "TRUE";
    signal selected, selected_q, clock_q, pending, read_phase : std_logic;
    signal write_word : std_logic;
    signal selector : natural range 0 to 16#7fffffff#;
    signal clocks : natural range 0 to 34;
    signal incoming : std_logic_vector(32 downto 0);
    signal reply_shift : word;
    signal reply_bit : std_logic;
    signal stock_startup, stock_shadow, stock_lane_a, stock_lane_b : word;
    signal lease_remaining : natural range 0 to AUDIO_LEASE_CYCLES;
    signal lease_live : std_logic;
    signal sec_stage, sec_snapshot, nco_stage : std_logic_vector(47 downto 0);
    signal ns_stage, ns_snapshot : std_logic_vector(29 downto 0);
    type reply_table is array (0 to 31) of word;
    signal read_words : reply_table;
    signal reg_sel : std_logic_vector(0 to 35); -- 0..29 extension, 30..35 stock
    signal read_data : word;
begin
    -- PA5 is oversampled as data, not used as a fabric clock. PC1 excludes the PLL path.
    selected <= pins(3) and not pins(2) when ENABLE_MCU_WIRE else '0';
    write_word <= '1' when selected = '0' and selected_q = '1' and pins(3) = '1' and
        clocks = 33 and incoming(32) = '0' and pending = '1' and read_phase = '0' else '0';
    mcu_pa6_oe_o <= '1' when reset_n = '1' and ENABLE_MCU_WIRE and
        mcu_pc1_i = '1' and mcu_pc0_i = '0' and selected = '1' and selected_q = '1' and
        pending = '1' and read_phase = '1' and clocks <= 33 else '0';
    mcu_pa6_o <= reply_bit and mcu_pa6_oe_o;
    audio_permit_o <= reset_n and audio_ready_i and lease_live;

    -- Decode during the gap between command and data phases. Only the selects
    -- are registered here; live status is sampled when reply_shift is loaded.
    process(sys_clk)
    begin
        if rising_edge(sys_clk) then
            for i in 0 to 29 loop
                reg_sel(i) <= '1' when selector = EXT+i else '0';
            end loop;
            reg_sel(30) <= '1' when selector = 16#10# else '0';
            reg_sel(31) <= '1' when selector = 16#0f# else '0';
            reg_sel(32) <= '1' when selector = 16#0b# else '0';
            reg_sel(33) <= '1' when selector = 16#0e# else '0';
            reg_sel(34) <= '1' when selector = 16#20090# else '0';
            reg_sel(35) <= '1' when selector = 16#30090# else '0';
        end if;
    end process;
    read_words(0 to 15) <= (0 => x"53313601",
        1 => (31 downto 3 => '0') & audio_permit_o & lease_live & audio_ready_i,
        5 => sec_snapshot(31 downto 0), 6 => x"0000" & sec_snapshot(47 downto 32),
        7 => "00" & ns_snapshot, 13 => pll_probe_i, 14 => x"48413031" and (word'range => card_ready_i),
        others => (others => '0'));
    read_words(30 to 31) <= (x"80030002", x"0000000c");
    process(all)
        variable data : word;
    begin
        data := (others => '0');
        for i in read_words'range loop
            data := data or (read_words(i) and (word'range => reg_sel(i)));
        end loop;
        read_data <= data;
    end process;

    process (sys_clk, reset_n)
    begin
        if reset_n = '0' then
            pins_meta <= (others => '1');
            pins <= (others => '1');
            selected_q <= '0';
            clock_q <= '1';
            pending <= '0';
            read_phase <= '0';
            selector <= 0;
            clocks <= 0;
            incoming <= (others => '0');
            reply_shift <= (others => '0');
            reply_bit <= '0';
            stock_startup <= (others => '0');
            stock_shadow <= (others => '0');
            stock_lane_a <= (others => '0');
            stock_lane_b <= (others => '0');
            lease_remaining <= 0;
            lease_live <= '0';
            tx_cfg_addr_o <= (others => '0');
            rx_cfg_addr_o <= (others => '0');
            tx_cfg_data_o <= (others => '0');
            rx_cfg_data_o <= (others => '0');
            tx_cfg_we_o <= '0';
            rx_cfg_we_o <= '0';
            sec_stage <= (others => '0');
            ns_stage <= (others => '0');
            sec_snapshot <= (others => '0');
            ns_snapshot <= (others => '0');
            nco_stage <= (others => '0');
            phc_sec_o <= (others => '0');
            phc_ns_o <= (others => '0');
            phc_set_o <= '0';
            phc_phase_jump_o <= '0';
            phc_freq_o <= (others => '0');
            phc_nco_o <= (others => '0');
            phc_nco_valid_o <= '0';
        elsif rising_edge(sys_clk) then
            pins_meta <= mcu_pc1_i & mcu_pc0_i & mcu_pa7_i & mcu_pa5_i;
            pins <= pins_meta;
            selected_q <= selected;
            clock_q <= pins(0);
            tx_cfg_we_o <= '0';
            rx_cfg_we_o <= '0';
            phc_set_o <= '0';
            phc_phase_jump_o <= '0';
            phc_nco_valid_o <= '0';

            -- The address has already been decoded while the payload shifted in.
            if write_word = '1' and reg_sel(8) = '1' then
                case incoming(31 downto 0) is
                    when x"00000001" | x"00000002" =>
                        -- Set uses normalized unsigned ns; jump uses a signed delta.
                        if incoming(1) = '1' or unsigned(ns_stage) < 1_000_000_000 then
                            phc_sec_o <= sec_stage;
                            phc_ns_o <= ns_stage;
                            phc_set_o <= incoming(0);
                            phc_phase_jump_o <= incoming(1);
                        end if;
                    when x"00000004" =>
                        sec_snapshot <= phc_sec_i;
                        ns_snapshot <= phc_ns_i;
                    when others => null;
                end case;
            end if;

            if audio_ready_i /= '1' then
                lease_remaining <= 0;
                lease_live <= '0';
            elsif AUDIO_LEASE_CYCLES /= 0 and lease_live = '1' then
                lease_remaining <= lease_remaining - 1;
                -- Drop permit on the 1 -> 0 edge, not a cycle after expiry.
                if lease_remaining = 1 then lease_live <= '0'; end if;
            end if;

            if write_word = '1' then
                if reg_sel(32) = '1' then stock_startup <= incoming(31 downto 0); end if;
                if reg_sel(33) = '1' then stock_shadow <= incoming(31 downto 0); end if;
                if reg_sel(34) = '1' then stock_lane_a <= incoming(31 downto 0); end if;
                if reg_sel(35) = '1' then stock_lane_b <= incoming(31 downto 0); end if;
                if reg_sel(2) = '1' then
                    tx_cfg_addr_o <= incoming(17 downto 8);
                    tx_cfg_data_o <= incoming(7 downto 0);
                    tx_cfg_we_o <= '1';
                end if;
                if reg_sel(3) = '1' then
                    rx_cfg_addr_o <= incoming(17 downto 8);
                    rx_cfg_data_o <= incoming(7 downto 0);
                    rx_cfg_we_o <= '1';
                end if;
                if reg_sel(4) = '1' then
                    if incoming(31 downto 0) = x"00000000" then
                        lease_remaining <= 0;
                        lease_live <= '0';
                    elsif incoming(31 downto 0) = x"00000001" and audio_ready_i = '1' then
                        lease_remaining <= AUDIO_LEASE_CYCLES;
                        lease_live <= '1';
                    end if;
                end if;
                if reg_sel(5) = '1' then sec_stage(31 downto 0) <= incoming(31 downto 0); end if;
                if reg_sel(6) = '1' then sec_stage(47 downto 32) <= incoming(15 downto 0); end if;
                if reg_sel(7) = '1' then ns_stage <= incoming(29 downto 0); end if;
                if reg_sel(9) = '1' then phc_freq_o <= signed(incoming(19 downto 0)); end if;
                if reg_sel(10) = '1' then nco_stage(31 downto 0) <= incoming(31 downto 0); end if;
                if reg_sel(11) = '1' then nco_stage(47 downto 32) <= incoming(15 downto 0); end if;
                if reg_sel(12) = '1' and incoming(31 downto 0) = x"00000001" then
                    phc_nco_o <= signed(nco_stage);
                    phc_nco_valid_o <= '1';
                end if;
            end if;

            if selected = '1' and selected_q = '0' then
                clocks <= 0;
                incoming <= (others => '0');
                reply_bit <= '0'; -- Discarded leading clock.
                if pending = '1' and read_phase = '1' then
                    reply_shift <= read_data;
                end if;
            elsif selected = '1' then
                if pins(0) = '1' and clock_q = '0' and clocks < 34 then
                    clocks <= clocks + 1;
                    incoming <= incoming(31 downto 0) & pins(1);
                end if;
                if pins(0) = '0' and clock_q = '1' and pending = '1' and read_phase = '1' and
                   clocks >= 1 and clocks <= 32 then
                    reply_bit <= reply_shift(31);
                    reply_shift <= reply_shift(30 downto 0) & '0';
                end if;
            elsif pins(3) = '0' then
                pending <= '0'; -- Separate PLL transaction; never commit it as a register write.
            elsif selected_q = '1' then
                pending <= '0';
                if clocks = 33 then
                    if incoming(32) = '1' then
                        -- A new tagged command also resynchronizes an abandoned transaction.
                        pending <= '1';
                        read_phase <= incoming(31);
                        selector <= to_integer(unsigned(incoming(30 downto 0)));
                    end if;
                end if;
            end if;
        end if;
    end process;

    no_packets : if not ENABLE_MCU_WIRE generate
        read_words(16 to 29) <= (others => (others => '0'));
        rx_pkt_ready_o <= '0';
        tx_pkt_valid_o <= '0';
        tx_pkt_last_o <= '0';
        tx_pkt_port_o <= '0';
        tx_pkt_data_o <= (others => '0');
    end generate;

    packets : if ENABLE_MCU_WIRE generate
        constant MAX_BYTES : positive := 1518;
        constant MIN_BYTES : positive := 14;
        type packet_ram is array (0 to MAX_BYTES-1) of std_logic_vector(7 downto 0);
        signal rx_ram, tx_ram : packet_ram;
        signal rx_count, tx_count : natural range 0 to MAX_BYTES;
        signal rx_index, tx_index : natural range 0 to MAX_BYTES-1;
        signal rx_byte, tx_byte : std_logic_vector(7 downto 0);
        signal tx_byte_last : std_logic;
        signal rx_held, rx_bad, rx_oob, rx_drop, rx_port, rx_ts : std_logic;
        signal tx_bad, tx_rejected, tx_ok, tx_ts, tx_result_port : std_logic;
        signal rx_sec, tx_sec : std_logic_vector(47 downto 0);
        signal rx_ns, tx_ns : std_logic_vector(29 downto 0);
        type tx_state is (staging, fetch, sending, await_event, result_held);
        signal state : tx_state;
        signal tx_busy, tx_result, rx_take, tx_last_take : std_logic;
        signal tx_append, tx_clear_count : std_logic;
        alias payload : word is incoming(31 downto 0);
    begin
        rx_pkt_ready_o <= reset_n and not rx_held;
        rx_take <= rx_pkt_ready_o and rx_pkt_valid_i;
        tx_pkt_valid_o <= '1' when reset_n = '1' and state = sending else '0';
        tx_pkt_last_o <= tx_byte_last when state = sending else '0';
        tx_last_take <= tx_pkt_valid_o and tx_pkt_last_o and tx_pkt_ready_i;
        tx_pkt_data_o <= tx_byte when tx_pkt_valid_o = '1' else (others => '0');
        tx_busy <= '1' when state = fetch or state = sending or state = await_event else '0';
        tx_result <= '1' when state = result_held else '0';

        read_words(16 to 29) <= (16 => x"504b5401",
            17 => (31 downto 10 => '0') & tx_result_port & rx_port & tx_rejected & tx_ts & tx_ok &
                tx_result & tx_busy & rx_drop & rx_ts & rx_held,
            18 => std_logic_vector(to_unsigned(rx_count, 32)), 20 => x"000000" & rx_byte,
            21 => rx_sec(31 downto 0), 22 => x"0000" & rx_sec(47 downto 32), 23 => "00" & rx_ns,
            27 => tx_sec(31 downto 0), 28 => x"0000" & tx_sec(47 downto 32), 29 => "00" & tx_ns,
            others => (others => '0'));

        -- The address select has settled during the 33-clock data phase.
        -- Advance the RAM write address on precisely the edge that stores the byte.
        tx_append <= '1' when write_word = '1' and reg_sel(25) = '1' and
            state = staging and tx_count < MAX_BYTES and tx_bad = '0' else '0';
        tx_clear_count <= '1' when write_word = '1' and reg_sel(26) = '1' and
            ((state = staging and payload = x"00000002") or
             (state = result_held and payload = x"00000004")) else '0';
        process(sys_clk, reset_n)
        begin
            if reset_n = '0' then
                tx_count <= 0;
            elsif rising_edge(sys_clk) then
                if tx_clear_count = '1' then
                    tx_count <= 0;
                elsif tx_append = '1' then
                    tx_count <= tx_count + 1;
                end if;
            end if;
        end process;

        -- Synchronous read, no reset on storage. Ownership/bounds guard visibility.
        process (sys_clk)
        begin
            if rising_edge(sys_clk) then
                if rx_take = '1' and rx_count < MAX_BYTES then
                    rx_ram(rx_count) <= rx_pkt_data_i;
                end if;
                if rx_held = '1' and rx_oob = '0' then
                    rx_byte <= rx_ram(rx_index);
                else
                    rx_byte <= (others => '0');
                end if;
                if reset_n = '1' and tx_append = '1' then
                    tx_ram(tx_count) <= payload(7 downto 0);
                end if;
                if state = fetch then
                    tx_byte <= tx_ram(tx_index);
                    tx_byte_last <= '1' when tx_index + 1 = tx_count else '0';
                end if;
            end if;
        end process;

        process (sys_clk, reset_n)
        begin
            if reset_n = '0' then
                rx_count <= 0;
                rx_index <= 0;
                rx_held <= '0';
                rx_bad <= '0';
                rx_oob <= '1';
                rx_drop <= '0';
                rx_port <= '0';
                rx_ts <= '0';
                rx_sec <= (others => '0');
                rx_ns <= (others => '0');
                tx_index <= 0;
                tx_bad <= '0';
                tx_rejected <= '0';
                tx_ok <= '0';
                tx_ts <= '0';
                tx_result_port <= '0';
                tx_pkt_port_o <= '0';
                tx_sec <= (others => '0');
                tx_ns <= (others => '0');
                state <= staging;
            elsif rising_edge(sys_clk) then
                if write_word = '1' then
                    if reg_sel(17) = '1' then
                        if payload(0) = '1' then rx_drop <= '0'; end if;
                        if payload(1) = '1' then tx_rejected <= '0'; end if;
                    end if;
                    if reg_sel(19) = '1' then
                        if rx_held = '1' and unsigned(payload) < rx_count then
                            rx_index <= to_integer(unsigned(payload(10 downto 0)));
                            rx_oob <= '0';
                        else
                            rx_oob <= '1';
                        end if;
                    end if;
                    if reg_sel(24) = '1' and payload = x"00000001" and rx_held = '1' then
                        rx_held <= '0';
                        rx_oob <= '1';
                        rx_count <= 0;
                        rx_port <= '0';
                        rx_ts <= '0';
                        rx_sec <= (others => '0');
                        rx_ns <= (others => '0');
                    end if;
                    if reg_sel(25) = '1' then
                        if state /= staging then
                            tx_rejected <= '1';
                        elsif tx_count = MAX_BYTES or tx_bad = '1' then
                            tx_bad <= '1';
                            tx_rejected <= '1';
                        end if;
                    end if;
                    if reg_sel(26) = '1' then
                        case payload is
                            when x"00000001" | x"00000101" =>
                                if state = staging and tx_bad = '0' and tx_count >= MIN_BYTES then
                                    tx_pkt_port_o <= payload(8);
                                    tx_index <= 0;
                                    state <= fetch;
                                else
                                    tx_rejected <= '1';
                                end if;
                            when x"00000002" =>
                                if state = staging then
                                    tx_bad <= '0';
                                else
                                    tx_rejected <= '1';
                                end if;
                            when x"00000004" =>
                                if state = result_held then
                                    state <= staging;
                                    tx_ok <= '0';
                                    tx_ts <= '0';
                                    tx_result_port <= '0';
                                    tx_sec <= (others => '0');
                                    tx_ns <= (others => '0');
                                end if;
                            when others =>
                                tx_rejected <= '1';
                        end case;
                    end if;
                end if;

                if rx_take = '1' then
                    if rx_pkt_last_i = '1' then
                        rx_bad <= '0';
                        if rx_bad = '1' or rx_count = MAX_BYTES or rx_count + 1 < MIN_BYTES then
                            rx_count <= 0;
                            rx_drop <= '1';
                        else
                            rx_count <= rx_count + 1;
                            rx_held <= '1';
                            rx_port <= rx_pkt_port_i;
                            if rx_pkt_ts_valid_i = '1' and unsigned(rx_pkt_ns_i) < 1_000_000_000 then
                                rx_ts <= '1';
                                rx_sec <= rx_pkt_sec_i;
                                rx_ns <= rx_pkt_ns_i;
                            end if;
                        end if;
                    elsif rx_count < MAX_BYTES then
                        rx_count <= rx_count + 1;
                    else
                        rx_bad <= '1';
                    end if;
                end if;
                if rx_pkt_drop_i = '1' then rx_drop <= '1'; end if;

                if state = fetch then
                    state <= sending;
                elsif state = sending and tx_pkt_ready_i = '1' then
                    if tx_pkt_last_o = '1' then
                        state <= await_event;
                    else
                        tx_index <= tx_index + 1;
                        state <= fetch;
                    end if;
                end if;
                if tx_event_i = '1' and (state = await_event or tx_last_take = '1') then
                    state <= result_held;
                    tx_result_port <= tx_event_port_i;
                    if tx_event_port_i = tx_pkt_port_o and tx_event_ok_i = '1' then
                        tx_ok <= '1';
                        if tx_event_ts_valid_i = '1' and unsigned(tx_event_ns_i) < 1_000_000_000 then
                            tx_ts <= '1';
                            tx_sec <= tx_event_sec_i;
                            tx_ns <= tx_event_ns_i;
                        end if;
                    end if;
                end if;
            end if;
        end process;
    end generate;
end architecture;
