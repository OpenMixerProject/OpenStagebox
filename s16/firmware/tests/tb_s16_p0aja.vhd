library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.env.all;
use std.textio.all;

entity tb_s16_p0aja is
    generic (packet_test : boolean := false; pll_test : boolean := false; preamp_test : boolean := false);
end entity;

architecture sim of tb_s16_p0aja is
    subtype byte is std_logic_vector(7 downto 0);
    subtype sample is std_logic_vector(23 downto 0);
    type octets is array (natural range <>) of byte;
    type dibits is array (0 to 1) of std_logic_vector(1 downto 0);
    signal clk16, sck, mosi, miso, nrst, mclk, bclk, fs, dac : std_logic := '0';
    signal da_mclk, da_bclk, da_fs : std_logic;
    signal duty_periods, tx_changes : natural := 0;
    signal high40_low40, high45_low45 : natural := 0;
    signal sync_pads, bit_pads : std_logic_vector(0 to 1);
    signal clock_run : boolean := true;
    signal sel : std_logic := '1';
    signal ref, dv, txen : std_logic_vector(0 to 1) := "00";
    signal rx, tx : dibits := (others => "00");
    signal adc : std_logic_vector(1 downto 0) := "00";
    signal capture_count : dibits := (others => "00");
    signal transit_seen, return_seen : std_logic_vector(0 to 1) := "00";
    signal downstream_only_seen : std_logic_vector(0 to 1) := "00";
    signal decoded_frames : natural := 0;
    signal revoking : boolean := false;
    signal restart_checked : boolean := false;
    signal default_pads : std_logic_vector(16 downto 0);
    signal pll_return, pll_ref, pll_cs, pll_sck, pll_din : std_logic := '0';
    signal return_half : time := 0 ns;
    signal ref_edges, writes_seen : natural := 0;
    signal unused_pll : std_logic_vector(3 downto 0);
    signal pa2 : std_logic := '1';
    signal card_tx, card_reset, safe_tx, safe_reset : std_logic;
    signal uart_start, uart_checked : boolean := false;
    constant uart_bit : time := 1 sec / 38400;
    constant gain_command : string := "*1G70070#";
    -- OCP.1 CommandRrq(SetSetting(7), object 1000), with the local unicast
    -- addresses and checksums of the bench endpoint, not a multicast PTP frame.
    constant gain_packet : octets := (
        x"02",x"00",x"00",x"00",x"00",x"11",x"02",x"00",x"00",x"00",x"00",x"01",x"08",x"00",
        x"45",x"00",x"00",x"38",x"00",x"00",x"40",x"00",x"40",x"11",x"b7",x"52",
        x"c0",x"a8",x"01",x"01",x"c0",x"a8",x"01",x"11",x"c3",x"50",x"fd",x"e8",x"00",x"24",x"f3",x"52",
        x"3b",x"00",x"04",x"00",x"00",x"00",x"1b",x"01",x"00",x"01",x"00",x"00",x"00",x"12",
        x"12",x"34",x"56",x"78",x"00",x"00",x"03",x"e8",x"00",x"05",x"00",x"02",x"01",x"07");
    type times is array (0 to 3) of time;
    signal peer_sfd : times := (others => 0 ns);
    signal ingress_a_sfd, ingress_b_sfd : time := 0 ns;
    signal peer_step : natural := 0;
    signal req_sfd, transit_end : time := 0 ns;
    signal req_count : natural := 0;
    constant control_base : natural := 16#01000000#;
    constant prefix : octets := (x"55",x"55",x"55",x"55",x"55",x"55",x"55",x"d5");

    function b(n : natural) return byte is
    begin return std_logic_vector(to_unsigned(n mod 256,8)); end function;
    function lane(frame, c : natural) return sample is
    begin return std_logic_vector(to_unsigned(16#820193#+frame*16#0307#+c*16#07191d#,24)); end function;
    function returned(n,c : natural) return sample is
    begin return std_logic_vector(to_unsigned(16#81bcf1#+n*16#0803#+c*16#0b407#,24)); end function;
    function checksum(p : octets; seed : natural := 0) return std_logic_vector is
        variable sum : natural := seed;
    begin
        for i in 0 to p'length/2-1 loop
            sum := sum + 256*to_integer(unsigned(p(p'low+2*i))) + to_integer(unsigned(p(p'low+2*i+1)));
        end loop;
        while sum > 65535 loop sum := sum/65536 + sum mod 65536; end loop;
        return std_logic_vector(to_unsigned(65535-sum,16));
    end function;

    function wire(body_data : octets) return octets is
        variable crc : unsigned(31 downto 0) := (others => '1');
        variable tail : octets(0 to 3);
    begin
        for i in body_data'range loop
            crc := crc xor resize(unsigned(body_data(i)),32);
            for i in 0 to 7 loop
                if crc(0) = '1' then crc := shift_right(crc,1) xor x"edb88320";
                else crc := shift_right(crc,1); end if;
            end loop;
        end loop;
        crc := not crc;
        for i in 0 to 3 loop tail(i) := std_logic_vector(crc(8*i+7 downto 8*i)); end loop;
        return prefix & body_data & tail;
    end function;

    function transit(src : natural; length : positive := 60) return octets is
        variable p : octets(0 to length-1);
    begin
        p(0 to 13) := (x"02",x"00",x"00",x"00",x"10",b(1-src),x"02",x"00",x"00",x"00",x"10",b(src),x"88",x"b5");
        for i in 14 to p'high loop p(i) := b(18+53*i+72*src); end loop;
        return wire(p);
    end function;

    function ptp(kind, seq, ns : natural) return octets is
        variable p : octets(0 to 95) := (others => x"00");
        variable last : natural := 85;
        variable ck : std_logic_vector(15 downto 0);
        constant peer_id : octets := (x"10",x"20",x"30",x"40",x"50",x"60",x"70",x"80",x"00",x"01");
        constant requester : octets := (x"02",x"00",x"00",x"ff",x"fe",x"00",x"00",x"11",x"00",x"01");
    begin
        if kind = 9 then last := 95; end if;
        p(0 to 5) := (x"01",x"00",x"5e",x"00",x"01",x"81");
        p(6 to 13) := (x"02",x"00",x"00",x"00",x"00",x"be",x"08",x"00");
        p(14) := x"45"; p(17) := b(last-13); p(22) := x"40"; p(23) := x"11";
        p(26 to 33) := (x"c0",x"a8",x"01",x"be",x"e0",x"00",x"01",x"81");
        p(34 to 39) := (x"01",x"3f",x"01",x"3f",x"00",b(last-33));
        p(42 to 45) := (b(kind), x"02", x"00", b(last-41));
        p(62 to 71) := peer_id;
        p(72 to 73) := (b(seq/256), b(seq));
        case kind is
            when 0 => p(48) := x"02"; -- two-step Sync
            when 1 =>
                p(11) := x"11"; p(29) := x"11";
                p(62 to 71) := requester; p(74) := x"01"; p(75) := x"7f";
            when 8 | 9 =>
                p(35) := x"40"; p(37) := x"40";
                if kind = 8 then p(74) := x"02";
                else p(74) := x"03"; p(86 to 95) := requester; end if;
                for i in 0 to 3 loop p(82+i) := b(ns/256**(3-i)); end loop;
            when others => null;
        end case;
        ck := checksum(p(14 to 33)); p(24 to 25) := (ck(15 downto 8),ck(7 downto 0));
        return p(0 to last);
    end function;

    function returns_packet(stamp : natural := 80; group_last : natural := 16#5a#) return octets is
        constant channels : positive := 8;
        -- 239.18.52.90:5012, dynamic PT 97. Lengths and checksums are filled below.
        constant header : std_logic_vector(431 downto 0) :=
            x"01005e12345a0200000000be0800450000002468000040110000c0a801beef12345a2345139400000000806118be000000609876abcd";
        variable p : octets(0 to 53+48*3*channels);
        variable s : sample;
        variable ck : std_logic_vector(15 downto 0);
    begin
        for i in 0 to 53 loop p(i) := header(431-8*i downto 424-8*i); end loop;
        p(5) := b(group_last); p(33) := b(group_last);
        p(16) := b((p'length-14)/256); p(17) := b(p'length-14);
        p(38) := b((p'length-34)/256); p(39) := b(p'length-34);
        p(45) := b(stamp); -- Distinct sequence low byte.
        p(49) := b(stamp);
        for n in 0 to 47 loop
            for c in 0 to channels-1 loop
                s := returned(stamp+n,c);
                for j in 0 to 2 loop p(54+3*(n*channels+c)+j) := s(23-8*j downto 16-8*j); end loop;
            end loop;
        end loop;
        ck := checksum(p(14 to 33)); p(24 to 25) := (ck(15 downto 8),ck(7 downto 0));
        ck := checksum(p(34 to p'high),16#c0a8#+16#01be#+16#ef12#+16#3400#+group_last+17+p'length-34);
        p(40 to 41) := (ck(15 downto 8),ck(7 downto 0));
        return wire(p);
    end function;
begin
    clk16 <= not clk16 after 31.25 ns when clock_run else '0';
    dut : entity work.s16_p0aja_top
        generic map (ENABLE_RMII_PADS => true, ENABLE_CONVERTER_PADS => not preamp_test,
                     ENABLE_MCU_WIRE => true, ENABLE_UNDISCIPLINED_AUDIO => not preamp_test, PHY_RESET_CYCLES => 32,
                     ENABLE_CS2000_PROBE => pll_test, ENABLE_PREAMP_CARD_PADS => not packet_test)
        port map (clk16, dv(0), '0', dv(1), '0', rx(0), rx(1), txen(0), txen(1), ref(0), ref(1), nrst,
                  tx(0), tx(1), sck, mosi, sel, '1', miso, adc, mclk, bclk, fs, da_mclk, da_bclk, da_fs, dac,
                  pll_return, pll_ref, pll_cs, pll_sck, pll_din,
                  pa2, card_tx, card_reset);
    safe : entity work.s16_p0aja_top
        port map (clk16, '0', '0', '0', '0', "00", "00", default_pads(0), default_pads(1),
                  default_pads(2), default_pads(3), default_pads(4), default_pads(6 downto 5),
                  default_pads(8 downto 7), sck, mosi, sel, '1', default_pads(9), adc,
                  default_pads(10), default_pads(11), default_pads(12), default_pads(13),
                  default_pads(14), default_pads(15), default_pads(16),
                  '0', unused_pll(0), unused_pll(1), unused_pll(2), unused_pll(3),
                  pa2, safe_tx, safe_reset);

    process
        variable frame : std_logic_vector(9 downto 0);
    begin
        wait until uart_start;
        for i in gain_command'range loop
            frame := '1' & b(character'pos(gain_command(i))) & '0';
            for j in 0 to 9 loop pa2 <= frame(j); wait for uart_bit; end loop;
        end loop;
        wait;
    end process;
    process
        variable octet : byte;
    begin
        wait until uart_start;
        for i in gain_command'range loop
            wait until falling_edge(card_tx) for 2*uart_bit;
            assert falling_edge(card_tx) severity failure;
            wait for uart_bit/2; assert card_tx = '0' severity failure;
            for j in 0 to 7 loop wait for uart_bit; octet(j) := card_tx; end loop;
            wait for uart_bit;
            assert card_tx = '1' and card_reset = '1' and octet = b(character'pos(gain_command(i)))
                report "card-side 38400 8N1 frame mismatch" severity failure;
        end loop;
        uart_checked <= true;
        report "PASS: P11 -> C6 card UART decoded *1G70070# at 38400 8N1";
        wait;
    end process;

    probe : if pll_test generate
        type frames is array (natural range <>) of std_logic_vector(23 downto 0);
        constant spi : frames := (x"9e0509",x"9e1708",x"9e1608",x"9e1e00",x"9e0401",x"9e0600",
                                  x"9e0720",x"9e0800",x"9e0900",x"9e0307",x"9e0200",x"9e0501");
    begin
        pll_return <= not pll_return after return_half when return_half > 0 ns else '0';
        process(pll_ref) begin if rising_edge(pll_ref) then ref_edges <= ref_edges+1; end if; end process;
        postponed process(all) begin
            if now > 0 ns then
                assert (mclk & bclk & fs & da_mclk & da_bclk & da_fs & dac) = std_logic_vector'("ZZZZZZZ")
                    report "clock probe drove a converter pad" severity failure;
            end if;
        end process;
        process
            variable got : std_logic_vector(23 downto 0);
            variable edge_at : time;
        begin
            wait until rising_edge(pll_sck); assert pll_cs = '1' severity failure;
            edge_at := now;
            wait until falling_edge(pll_sck);
            assert now-edge_at = 640 ns and pll_cs = '1' report "CS2000 mode pulse" severity failure;
            edge_at := now;
            for i in spi'range loop
                wait until falling_edge(pll_cs) or rising_edge(pll_sck);
                assert pll_cs = '0' and pll_sck = '0' and
                    ((i = spi'low and now-edge_at = 640 ns) or
                     (i /= spi'low and now-edge_at = 1920 ns))
                    report "CS2000 select gap or extra mode pulse" severity failure;
                edge_at := now;
                for j in got'range loop
                    wait until rising_edge(pll_sck);
                    assert pll_cs = '0' and now-edge_at = 640 ns severity failure;
                    got(j) := pll_din;
                    edge_at := now;
                    wait until falling_edge(pll_sck);
                    assert pll_cs = '0' and now-edge_at = 640 ns severity failure;
                    edge_at := now;
                end loop;
                wait until rising_edge(pll_cs) or rising_edge(pll_sck);
                assert pll_cs = '1' and pll_sck = '0' and now-edge_at = 640 ns
                    report "CS2000 select hold or extra SPI bit" severity failure;
                assert got = spi(i) report "CS2000 write " & to_hstring(got) severity failure;
                edge_at := now;
                writes_seen <= i+1;
            end loop;
            wait until falling_edge(pll_cs) or rising_edge(pll_sck);
            assert false report "CS2000 transmitter did not idle after the last write" severity failure;
        end process;
    end generate;

    assert mclk = bclk and da_mclk = bclk and da_bclk = bclk
        report "C4/A5/K3/K1 must have identical pad waveforms" severity failure;
    process(da_mclk)
        variable rise, fall, period : time := 0 ns;
    begin
        if is_x(da_mclk) then rise := 0 ns; fall := 0 ns;
        elsif falling_edge(da_mclk) then fall := now;
        elsif rising_edge(da_mclk) then
            if rise /= 0 ns then
                period := now-rise;
                assert 100*(fall-rise) >= 45*period and 100*(fall-rise) <= 55*period
                    report "DAC high " & time'image(fall-rise) & " / period " & time'image(period) severity failure;
                if period = 80 ns and fall-rise = 40 ns then high40_low40 <= high40_low40+1; end if;
                if period = 90 ns and fall-rise = 45 ns then high45_low45 <= high45_low45+1; end if;
                duty_periods <= duty_periods+1;
            end if;
            rise := now;
        end if;
    end process;
    postponed process(txen(0),tx(0)) begin
        if nrst = '1' then
            assert ref(0) = '0' and ref(0)'last_event = 0 ns
                report "Port A TX changed off falling REF" severity failure;
        end if;
    end process;
    process(ref(0)) begin
        if rising_edge(ref(0)) and nrst = '1' then
            if txen(0)'last_event = 10 ns or tx(0)'last_event = 10 ns then tx_changes <= tx_changes+1; end if;
            assert txen(0)'last_event >= 10 ns and tx(0)'last_event >= 10 ns
                report "Port A TX setup at PHY sampling edge" severity failure;
        end if;
    end process;
    postponed process(all) begin
        if now > 0 ns then
            assert default_pads = (default_pads'range => 'Z') report "default pad driven" severity failure;
            assert safe_tx = 'Z' and safe_reset = 'Z' severity failure;
            if pll_test or packet_test then
                assert card_tx = 'Z' and card_reset = 'Z' report "excluded card pad driven" severity failure;
            end if;
        end if;
    end process;

    sync_pads <= fs & da_fs;
    bit_pads <= bclk & da_bclk;
    sync_timing : for pad in 0 to 1 generate
        process
            variable last_rise : time := 0 ns;
            variable min_setup, min_hold : time := time'high;
            variable last_sync : std_logic := '0';
            variable pulses : natural := 0;
        begin
            wait on bit_pads(pad), sync_pads(pad), nrst;
            -- A high-Z transition on lock loss is pad isolation, not FS.
            if nrst /= '1' or is_x(sync_pads(pad)) or is_x(bit_pads(pad)) then
                last_rise := 0 ns;
            else
                if sync_pads(pad)'event and last_rise /= 0 ns then
                    min_hold := minimum(min_hold, now-last_rise);
                    assert now-last_rise >= 50 ns
                        report "FS hold at pad " & integer'image(pad) & ": " & time'image(now-last_rise) severity failure;
                end if;
                if rising_edge(bit_pads(pad)) then
                    if last_rise /= 0 ns and (sync_pads(pad) /= last_sync or sync_pads(pad)'event) then
                        min_setup := minimum(min_setup, sync_pads(pad)'last_event);
                        assert sync_pads(pad)'last_event >= 30 ns
                            report "FS setup at pad " & integer'image(pad) & ": " & time'image(sync_pads(pad)'last_event) severity failure;
                        if sync_pads(pad) = '0' then
                            pulses := pulses+1;
                            if pulses = 8 then
                                report "FS pad " & integer'image(pad) & " minimum setup/hold: "
                                    & time'image(min_setup) & " / " & time'image(min_hold);
                            end if;
                        end if;
                    end if;
                    last_rise := now;
                    last_sync := sync_pads(pad);
                end if;
            end if;
        end process;
    end generate;

    process
        procedure check_silent_clock_start is
            variable frame_start : time;
            variable edges : natural := 0;
        begin
            wait until dac /= 'Z' for 3 us;
            assert dac = '0' report "DAC data did not start silent" severity failure;
            wait until rising_edge(fs) or dac /= '0' for 25 us;
            assert rising_edge(fs) and dac = '0' report "silent frame clock did not start" severity failure;
            frame_start := now;
            loop
                wait until rising_edge(mclk) or rising_edge(fs) or dac /= '0' for 25 us;
                assert dac = '0' and now < frame_start + 25 us
                    report "DAC was not silent with running clocks before arm" severity failure;
                if rising_edge(mclk) then edges := edges+1; end if;
                exit when rising_edge(fs);
            end loop;
            assert edges = 256 and now - frame_start >= 20.78 us and now - frame_start <= 20.88 us
                report "expected 256 MCLK cycles per nominal 48 kHz frame" severity failure;
        end procedure;
    begin
        if pll_test or preamp_test then wait; end if;
        wait for 400 ns;
        assert dac = 'Z' and da_mclk = 'Z' and da_bclk = 'Z' and da_fs = 'Z'
            report "unlocked DAC pads are not high-Z" severity failure;
        check_silent_clock_start;
        report "PASS: shared C4/A5/K3 clock, 256 clocks/frame and silent DAC startup";
        if not packet_test then
            wait until clock_run;
            check_silent_clock_start;
            assert duty_periods > 50000 and tx_changes > 1000 severity failure;
            report "DAC periods: " & integer'image(duty_periods) & "; 40/40 ns: " & integer'image(high40_low40)
                & "; 45/45 ns: " & integer'image(high45_low45) & "; Port A TX changes: " & integer'image(tx_changes);
            restart_checked <= true;
        end if;
        wait;
    end process;

    process
        procedure phase(w : std_logic_vector(32 downto 0); variable result : out std_logic_vector(31 downto 0)) is
        begin
            sck <= '0'; sel <= '0'; wait for 100 ns;
            for i in 32 downto 0 loop
                mosi <= w(i); wait for 50 ns;
                sck <= '1'; wait for 50 ns;
                if i < 32 then result(i) := miso; end if;
                sck <= '0';
            end loop;
            wait for 70 ns; sel <= '1'; wait for 150 ns;
            assert miso = 'Z' report "MCU MISO driven outside selected read phase" severity failure;
        end procedure;
        procedure put(offset : natural; data : std_logic_vector(31 downto 0)) is
            variable unused : std_logic_vector(31 downto 0);
        begin
            phase('1' & std_logic_vector(to_unsigned(control_base+offset,32)),unused);
            phase('0' & data,unused);
        end procedure;
        procedure get(offset : natural; variable data : out std_logic_vector(31 downto 0)) is
            variable unused : std_logic_vector(31 downto 0);
        begin
            phase("11" & std_logic_vector(to_unsigned(control_base+offset,31)),unused);
            phase('0' & x"00000000",data);
        end procedure;
        procedure read_packet(port_no : natural; expected : octets; sfd : time; bias : integer;
                              variable stamp, peer_time : out integer) is
            variable w : std_logic_vector(31 downto 0);
        begin
            for poll in 0 to 10 loop
                get(17,w); exit when w(0) = '1';
            end loop;
            assert w(1 downto 0) = "11" and w(8) = std_logic'val(2+port_no)
                report "RX timestamp or ingress identity missing: " & to_hstring(w) severity failure;
            get(18,w); assert unsigned(w) = expected'length report "RX mailbox length/FCS" severity failure;
            get(21,w); assert unsigned(w) = 0 severity failure;
            get(22,w); assert unsigned(w) = 0 severity failure;
            get(23,w); stamp := to_integer(unsigned(w));
            assert abs(stamp-(sfd/1 ns+bias)) <= 40
                report "RX timestamp referenced to queue instead of RMII: delta=" & integer'image(stamp-(sfd/1 ns+bias)) severity failure;
            peer_time := 0;
            for i in expected'range loop
                put(19,std_logic_vector(to_unsigned(i-expected'low,32)));
                get(20,w);
                assert w = x"000000" & expected(i) report "RX packet mismatch at " & integer'image(i) severity failure;
                if i >= 82 and i <= 85 then peer_time := 256*peer_time+to_integer(unsigned(w(7 downto 0))); end if;
            end loop;
            get(23,w); assert to_integer(unsigned(w)) = stamp report "RX snapshot changed before ACK" severity failure;
            put(24,x"00000001");
        end procedure;
        file routes : text;
        variable row : line;
        variable selector, value : natural;
        variable rd : std_logic_vector(31 downto 0);
        variable first_edge, busy_start : time;
        variable bias, t1, t2, t3, t4, stamp, unused_time, offset, path, initial_bias : integer;
        constant req : octets := ptp(1,16#2437#,0);
    begin
        wait for 400 ns;
        assert nrst = '0' and txen = "00" and miso = 'Z' severity failure;
        if not packet_test and not pll_test then assert card_reset = '0' and card_tx = '1' severity failure; end if;
        assert default_pads = (default_pads'range => 'Z') and unused_pll = "ZZZZ" severity failure;
        wait until nrst = '1' for 3 us;
        assert nrst = '1' and now > 1 us severity failure;
        wait until rising_edge(ref(0));
        first_edge := now;
        wait for 1 ns;
        assert ref(1) = '1' severity failure;
        wait until rising_edge(ref(0));
        assert now-first_edge = 20 ns severity failure;
        get(0,rd); assert rd = x"53313601" report "MCU identity read failed" severity failure;
        get(14,rd);
        if not pll_test and not packet_test then
            assert rd = x"48413031" and card_reset = '1' and card_tx = '1' severity failure;
            if not preamp_test then uart_start <= true; end if;
        else
            assert rd = x"00000000" severity failure;
        end if;
        if preamp_test then
            get(16,rd); assert rd = x"504b5401" severity failure;
            get(1,rd); assert rd = x"00000000" severity failure;
            put(8,x"00000004"); first_edge := now-120 ns; get(7,rd);
            bias := to_integer(unsigned(rd))-first_edge/1 ns;
            for port_no in 0 to 1 loop
                peer_step <= port_no+1;
                if port_no = 0 then
                    wait until ingress_a_sfd /= 0 ns for 20 us; first_edge := ingress_a_sfd;
                else
                    wait until ingress_b_sfd /= 0 ns for 20 us; first_edge := ingress_b_sfd;
                end if;
                assert first_edge /= 0 ns severity failure;
                read_packet(port_no,gain_packet,first_edge,bias,stamp,unused_time);
            end loop;
            -- Stand in for the controller only after reading the complete
            -- OCP.1 setter from each physical ingress via the serial mailbox.
            uart_start <= true;
            wait until uart_checked for 3 ms;
            assert uart_checked and dac = 'Z' and pll_ref = 'Z' severity failure;
            report "PASS: preamp-only: both RMII unicast OCP.1 packets -> MCU mailbox; PA2 UART -> C6";
            finish;
        elsif pll_test then
            selector := ref_edges; wait for 100 us;
            assert abs(integer(ref_edges-selector)-2458) <= 2 report "unexpected P8 reference rate: " & integer'image(ref_edges-selector) severity failure;
            get(13,rd); assert rd = x"c0000000" report to_hstring(rd) severity failure;
            return_half <= 10.172526 ns; wait for 400 us;
            get(13,rd); assert writes_seen = 12 and rd(31 downto 12) = x"e0000" and
                abs(to_integer(unsigned(rd(11 downto 0)))-1007) <= 1 report to_hstring(rd) severity failure;
            put(4,x"00000001"); get(1,rd); assert rd(2) = '0' and rd(0) = '0' severity failure;
            return_half <= 20 ns; wait for 90 us;
            get(13,rd); assert rd = x"e0000200" report to_hstring(rd) severity failure;
            return_half <= 0 ns; wait for 90 us;
            get(13,rd); assert rd = x"e0000000" report to_hstring(rd) severity failure;
            report "PASS: P8 24.576 MHz, IC4 SPI, R9 divided return at three rates, converter pads isolated";
            finish;
        end if;
        get(1,rd); assert rd(2 downto 0) = "001" severity failure;
        if packet_test then
            get(16,rd); assert rd = x"504b5401" severity failure;
            put(8,x"00000004"); first_edge := now-120 ns; get(7,rd);
            bias := to_integer(unsigned(rd))-first_edge/1 ns;
            initial_bias := bias;
            -- Peer A and B inject at different offsets. Hold the first MCU
            -- snapshot while the second frame reaches the transfer buffer.
            peer_step <= 1;
            wait until peer_sfd(1) /= 0 ns;
            read_packet(1,ptp(0,16#2437#,0),peer_sfd(0),bias,t2,unused_time);
            get(17,rd);
            assert rd(2) = '1' report "overflow did not reach the MCU sticky status" severity failure;
            put(17,x"00000001");
            get(17,rd); assert rd(2) = '0' severity failure;
            read_packet(1,ptp(8,16#2437#,peer_sfd(0)/1 ns+30_000-100),peer_sfd(1),bias,stamp,t1);
            peer_step <= 2;
            wait until peer_sfd(2) /= 0 ns;
            read_packet(0,ptp(0,16#9876#,0),peer_sfd(2),bias,stamp,unused_time);
            for i in req'range loop put(25,x"000000" & req(i)); end loop;
            peer_step <= 3;
            wait until txen(1) = '1'; -- Full-size A->B transit already owns B.
            busy_start := now;
            put(26,x"00000101");
            get(17,rd); assert rd(3) = '1' and rd(4) = '0' report "CPU TX did not queue behind transit" severity failure;
            for i in 0 to 30 loop get(17,rd); exit when rd(4) = '1'; end loop;
            assert rd(6 downto 4) = "111" and rd(9) = '1' and req_count = 1 severity failure;
            assert req_sfd > transit_end and req_sfd-busy_start > 100 us severity failure;
            get(27,rd); assert unsigned(rd) = 0 severity failure;
            get(28,rd); assert unsigned(rd) = 0 severity failure;
            get(29,rd); t3 := to_integer(unsigned(rd));
            assert abs(t3-(req_sfd/1 ns+bias)) <= 40 report "TX timestamp not from selected physical egress" severity failure;
            if peer_sfd(3) = 0 ns then wait until peer_sfd(3) /= 0 ns; end if;
            read_packet(1,ptp(9,16#2437#,req_sfd/1 ns+30_000+100),peer_sfd(3),bias,stamp,t4);
            get(29,rd); assert to_integer(unsigned(rd)) = t3 report "TX event was overwritten by response" severity failure;
            put(26,x"00000004");
            get(17,rd); assert rd(4 downto 3) = "00" severity failure;
            path := ((t2-t1)+(t4-t3))/2;
            offset := ((t2-t1)-(t4-t3))/2;
            assert abs(path-100) <= 20 and abs(offset-(bias-30_000)) <= 40 severity failure;
            put(5,x"00000000"); put(6,x"00000000");
            put(7,std_logic_vector(resize(to_signed(-offset,30),32))); put(8,x"00000002");
            put(8,x"00000004"); first_edge := now-120 ns; get(7,rd);
            bias := to_integer(unsigned(rd))-first_edge/1 ns;
            assert abs(bias-30_000) <= 40 report "PHC correction not observed" severity failure;
            put(4,x"00000001"); get(1,rd); assert rd(2 downto 0) = "111" severity failure;
            wait for 250 us; -- software policy timeout, not autonomous board PTP
            put(4,x"00000000"); get(1,rd); assert rd(2 downto 0) = "001" and dac = '0' severity failure;
            report "PASS: software PTP serial ABI; RMII timestamps, queued Delay_Req/Delay_Resp, path ns=" & integer'image(path)
                & " initial bias ns=" & integer'image(initial_bias) & " corrected bias ns=" & integer'image(bias)
                & " egress busy-to-request-SFD=" & time'image(req_sfd-busy_start);
            finish;
        end if;
        put(8,x"00000004"); get(7,rd);
        assert unsigned(rd) > 0 and unsigned(rd) < 100_000 report "PHC snapshot outside startup window" severity failure;
        file_open(routes,"oca-routes.txt",read_mode);
        while not endfile(routes) loop
            readline(routes,row); read(row,selector); read(row,value);
            put(selector,std_logic_vector(to_unsigned(value,32)));
        end loop;
        file_close(routes);
        put(4,x"00000001"); get(1,rd); assert rd(2 downto 0) = "111" severity failure;
        wait until decoded_frames = 48 for 6 ms;
        assert decoded_frames = 48 and capture_count = ("11","11") and transit_seen = "11" and return_seen(1) = '1'
            report "missing serial or Ethernet coverage" severity failure;
        wait until decoded_frames = 49 for 2 ms;
        assert decoded_frames = 49 report "missing DAC recovery" severity failure;
        wait until dac = '1' for 21 us;
        assert dac = '1' and now > 4 ms report "no live DAC during revoke test" severity failure;
        assert downstream_only_seen = "01" report "unsubscribed native RTP stream did not reach downstream" severity failure;
        revoking <= true;
        put(4,x"00000000");
        for i in 1 to 512 loop
            wait until rising_edge(da_bclk) for 100 ns;
            assert rising_edge(da_bclk) and dac = '0'
                report "DAC clocks stopped or data remained live after lease revoke" severity failure;
        end loop;
        get(1,rd); assert rd(2 downto 0) = "001" severity failure;
        clock_run <= false;
        wait for 200 ns;
        assert nrst = '0' and txen = "00" and miso = 'Z' severity failure;
        assert uart_checked and card_reset = '0' and card_tx = '1' severity failure;
        assert dac = 'Z' and da_mclk = 'Z' and da_bclk = 'Z' and da_fs = 'Z'
            report "DAC pads were not isolated after lock loss" severity failure;
        clock_run <= true;
        wait until nrst = '1' for 3 us;
        assert nrst = '1' severity failure;
        wait for 1 us;
        get(1,rd); assert rd(2 downto 0) = "001" severity failure;
        wait until restart_checked for 55 us;
        assert restart_checked report "silent DAC clock restart was not checked" severity failure;
        report "PASS: P0AJA MCU config/PHC/lease, 16 capture lanes, one 48 x 8 L24 return to XLR 1-8, underrun/recovery, reset/revoke";
        finish;
    end process;

    prior_audio : if not packet_test and not pll_test and not preamp_test generate
    -- Two milliseconds from the RTP timestamp to the ring read, then two
    -- frames for the parallel scan/midpoint and serial output stages.
    constant pad_delay : natural := 2*48+2;
    function playing(frame : natural) return boolean is
    begin
        return (frame >= 80+pad_delay and frame < 128+pad_delay) or
               (frame >= 192+pad_delay and frame < 240+pad_delay);
    end function;
    begin
    process
        variable s0,s1 : sample;
        variable word, expected : sample;
        variable frame : natural;
    begin
        -- The converters recognize FS on a rising BCLK, not on the FS transition.
        wait until rising_edge(bclk) and fs = '1' and nrst = '1';
        loop
            assert da_fs = '1' severity failure;
            -- First slot zero is one BCLK later. Label the vector by its
            -- 48 kHz time grid index in this unsteered, zero-epoch fixture.
            frame := (now / 1 ns * 48 + 500_000) / 1_000_000;
            for c in 0 to 7 loop
                s0 := lane(frame,c); s1 := lane(frame,8+c);
                for i in 0 to 31 loop
                    wait until falling_edge(bclk) or revoking;
                    if revoking then wait; end if;
                    -- Nonzero launch delay puts the new bit after the FPGA's
                    -- falling-edge observation, but before rising capture.
                    if i < 24 then adc <= s1(23-i) & s0(23-i) after 15 ns;
                    else adc <= "11" after 15 ns; end if;
                    wait until rising_edge(da_bclk) or revoking;
                    if revoking then wait; end if;
                    assert bclk = '1' and fs = da_fs severity failure;
                    assert (fs = '1') = (c = 7 and i = 31)
                        report "FS must be sampled exactly one bit before slot zero" severity failure;
                    if i < 24 then
                        word(23-i) := dac;
                    else
                        assert dac = '0' report "DAC slot padding not zero" severity failure;
                    end if;
                end loop;
                expected := x"000000";
                if playing(frame) then
                    expected := returned(frame-pad_delay,c);
                end if;
                assert word = expected report "DAC mismatch at frame " & integer'image(frame)
                    & " channel " & integer'image(c) & ": expected " & to_hstring(expected)
                    & " got " & to_hstring(word) severity failure;
            end loop;
            if playing(frame) then decoded_frames <= decoded_frames+1; end if;
        end loop;
    end process;

    ports_test : for port_no in 0 to 1 generate
        process
            procedure drive(p : octets) is
            begin
                wait until falling_edge(ref(port_no));
                for i in p'range loop
                    for d in 0 to 3 loop
                        rx(port_no) <= p(i)(2*d+1 downto 2*d);
                        dv(port_no) <= '1';
                        if i >= p'high-3 and d mod 2 = 0 then dv(port_no) <= '0'; end if;
                        wait until falling_edge(ref(port_no));
                    end loop;
                end loop;
                dv(port_no) <= '0';
            end procedure;
            procedure send_return(stamp, group_last : natural; transit_delay : time) is
            begin
                -- RTP labels the first sample. A live sender must first collect
                -- all 48 samples, then incur network delay and RMII serialization.
                wait for (stamp+48) * 1 ms / 48 + transit_delay - now;
                drive(returns_packet(stamp, group_last));
            end procedure;
        begin
            wait for 900 us; drive(transit(port_no));
            if port_no = 0 then
                send_return(80,16#5a#,100 us);
                -- Otherwise valid: same UDP port and eight-channel payload.
                -- The DAC must not play this unsubscribed group.
                send_return(128,16#5c#,100 us);
                send_return(192,16#5a#,50 us);
            end if;
            wait;
        end process;

        process
            variable p : octets(0 to 1217); -- 8 preamble/SFD + 54 headers + 1152 L24 + 4 FCS
            variable n,s,offset,stamp : natural;
            variable w, expected : sample;
            variable any_data, all_nonzero : boolean;
        begin
            wait until rising_edge(ref(port_no)) and txen(port_no) = '1';
            n := 0;
            while txen(port_no) = '1' loop
                assert n < 4*p'length severity failure;
                p(n/4)(2*(n mod 4)+1 downto 2*(n mod 4)) := tx(port_no);
                n := n+1;
                wait until rising_edge(ref(port_no));
            end loop;
            if not revoking then
                if n = 4*72 then
                    assert transit_seen(port_no) = '0' and p(0 to 71) = transit(1-port_no) severity failure;
                    transit_seen(port_no) <= '1';
                elsif p(14 to 19) = octets'(x"02",x"00",x"00",x"00",x"00",x"be") then
                    assert port_no = 1 and n = 4*p'length severity failure;
                    if p(13) = x"5c" then
                        assert downstream_only_seen(port_no) = '0' and p = returns_packet(128,16#5c#) severity failure;
                        downstream_only_seen(port_no) <= '1';
                    elsif return_seen(port_no) = '0' then
                        assert p = returns_packet severity failure;
                        return_seen(port_no) <= '1';
                    else
                        assert p = returns_packet(192) severity failure;
                    end if;
                else
                    assert n = 4*1218 and p(0 to 1217) = wire(p(8 to 1213))
                        report "board TX RMII frame length/FCS" severity failure;
                    s := to_integer(unsigned(p(61)));
                    assert s = 1 or s = 2 severity failure;
                    assert p(8 to 13) = octets'(x"01",x"00",x"5e",x"45",x"67",b(s))
                        and p(44 to 45) = octets'(x"13",b(146+s))
                        and p(50 to 51) = octets'(x"80",x"61") and p(58 to 60) = octets'(x"a1",x"b2",x"c3")
                        report "board TX RTP header" severity failure;
                    stamp := to_integer(unsigned(std_logic_vector'(p(54)&p(55)&p(56)&p(57))));
                    all_nonzero := true;
                    for f in 0 to 47 loop
                        any_data := false;
                        for c in 0 to 7 loop
                            offset := 62+3*(8*f+c);
                            w := p(offset)&p(offset+1)&p(offset+2);
                            -- The endpoint snapshots the preceding serial frame.
                            expected := x"000000";
                            if stamp+f > 0 then expected := lane(stamp+f-1,8*(s-1)+c); end if;
                            assert w = x"000000" or w = expected
                                report "ADC to RTP: sample " & integer'image(stamp+f)
                                    & " lane " & integer'image(8*(s-1)+c) & " expected " & to_hstring(expected)
                                    & " actual " & to_hstring(w) severity failure;
                            if c = 0 then any_data := w /= x"000000";
                            else assert any_data = (w /= x"000000") severity failure; end if;
                        end loop;
                        all_nonzero := all_nonzero and any_data;
                    end loop;
                    if all_nonzero then capture_count(port_no)(s-1) <= '1'; end if;
                end if;
            end if;
        end process;
    end generate;
    end generate;

    packet_peers : if packet_test or preamp_test generate
        peers : for j in 0 to 1 generate
            signal sync_at, follow_at, response_at, req_at, transit_at, unused_at : time := 0 ns;
            signal requests : natural := 0;
        begin
            a_meta : if j = 0 generate
                peer_sfd(2) <= sync_at;
                ingress_a_sfd <= sync_at;
            end generate;
            b_meta : if j = 1 generate
                peer_sfd(0) <= sync_at;
                ingress_b_sfd <= sync_at;
                peer_sfd(1) <= follow_at;
                peer_sfd(3) <= response_at;
                req_sfd <= req_at;
                req_count <= requests;
                transit_end <= transit_at;
            end generate;
            process
                procedure drive(p : octets; signal sfd : out time) is
                begin
                    wait until falling_edge(ref(j));
                    for i in 0 to p'length-1 loop
                        for d in 0 to 3 loop
                            rx(j) <= p(p'low+i)(2*d+1 downto 2*d);
                            dv(j) <= '1';
                            if i = 7 and d = 3 then sfd <= now+10 ns; end if;
                            if i >= p'length-4 and d mod 2 = 0 then dv(j) <= '0'; end if;
                            wait until falling_edge(ref(j));
                        end loop;
                    end loop;
                    dv(j) <= '0';
                end procedure;
                variable corrupt : octets(0 to 97) := wire(ptp(0,16#7777#,0));
            begin
                if preamp_test then
                    wait until peer_step = j+1;
                    drive(wire(gain_packet),sync_at);
                elsif j = 1 then
                    wait until peer_step = 1;
                    corrupt(corrupt'high) := corrupt(corrupt'high) xor x"80";
                    drive(corrupt,unused_at);
                    wait for 3 us;
                    drive(wire(ptp(0,16#2437#,0)),sync_at);
                    wait for 20 us;
                    drive(wire(ptp(8,16#2437#,peer_sfd(0)/1 ns+30_000-100)),follow_at);
                    wait for 20 us;
                    drive(wire(ptp(0,16#2468#,0)),unused_at); -- Forwarded, but both MCU RX buffers are held.
                    wait until req_count = 1;
                    wait for 20 us;
                    drive(wire(ptp(9,16#2437#,req_sfd/1 ns+30_000+100)),response_at);
                else
                    wait until peer_step = 2;
                    drive(wire(ptp(0,16#9876#,0)),sync_at);
                    wait until peer_step = 3;
                    drive(transit(0,1518),follow_at);
                end if;
                wait;
            end process;
            process
                variable p : octets(0 to 1529);
                variable n, kind : natural;
                variable sfd : time;
            begin
                wait until rising_edge(ref(j)) and txen(j) = '1';
                n := 0;
                while txen(j) = '1' loop
                    assert n < 4*p'length severity failure;
                    p(n/4)(2*(n mod 4)+1 downto 2*(n mod 4)) := tx(j);
                    if n = 31 then sfd := now; end if;
                    n := n+1;
                    wait until rising_edge(ref(j));
                end loop;
                assert n mod 4 = 0 and n >= 4*72 severity failure;
                assert p(0 to n/4-1) = wire(p(8 to n/4-5)) severity failure;
                if n = 4*1530 then
                    assert j = 1 and p = transit(0,1518) and transit_end = 0 ns severity failure;
                    transit_at <= now;
                else
                    kind := to_integer(unsigned(p(50)));
                    if j = 1 then
                        case kind is
                            when 0 => assert p(0 to n/4-1) = wire(ptp(0,16#9876#,0)) severity failure;
                            when 1 =>
                                assert req_count = 0 and p(0 to n/4-1) = wire(ptp(1,16#2437#,0)) severity failure;
                                req_at <= sfd;
                                requests <= 1;
                            when others => assert false report "unexpected B egress" severity failure;
                        end case;
                    else
                        case kind is
                            when 0 =>
                                assert p(0 to n/4-1) = wire(ptp(0,16#2437#,0)) or
                                       p(0 to n/4-1) = wire(ptp(0,16#2468#,0)) severity failure;
                            when 8 => assert p(0 to n/4-1) = wire(ptp(8,16#2437#,peer_sfd(0)/1 ns+30_000-100)) severity failure;
                            when 9 => assert p(0 to n/4-1) = wire(ptp(9,16#2437#,req_sfd/1 ns+30_000+100)) severity failure;
                            when others => assert false report "unexpected A egress" severity failure;
                        end case;
                    end if;
                end if;
            end process;
        end generate;
        process
        begin
            wait for 12 ms;
            assert false report "board software PTP watchdog" severity failure;
        end process;
    end generate;
end architecture;
