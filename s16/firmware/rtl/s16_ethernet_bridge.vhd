library ieee;
use ieee.std_logic_1164.all;
use work.crc32.all;

-- Two full-duplex 100 Mb/s PHYs on a common 50 MHz reference. The endpoint
-- MAC connects to the third port using the bridge's 25 MHz MII clock.
entity s16_ethernet_bridge is
    generic (LOCAL_MAC : std_logic_vector(47 downto 0) := x"020000000011";
             MAX_FRAME_BYTES : positive := 1522);
    port (
        ref_clk, reset_n : in std_logic;
        a_crs_dv, a_rx_er, b_crs_dv, b_rx_er : in std_logic;
        a_rxd, b_rxd : in std_logic_vector(1 downto 0);
        a_tx_en, b_tx_en : out std_logic;
        a_txd, b_txd : out std_logic_vector(1 downto 0);
        endpoint_clk : out std_logic;
        endpoint_tx_en : in std_logic;
        endpoint_txd : in std_logic_vector(3 downto 0);
        endpoint_rx_dv, endpoint_rx_er : out std_logic;
        endpoint_rxd : out std_logic_vector(3 downto 0);
        -- Pulses in the endpoint clock domain; indices 0=A, 1=B, 2=endpoint.
        overflow_o, invalid_o : out std_logic_vector(0 to 2);
        rx_sfd_o : out std_logic_vector(0 to 1) := "00";
        rx_stamps_i : in std_logic_vector(157 downto 0) := (others => '0');
        endpoint_stamp_o : out std_logic_vector(78 downto 0) := (others => '0');
        endpoint_port_o : out std_logic := '0';
        endpoint_bytes_o : out natural range 0 to MAX_FRAME_BYTES := 0;
        cpu_tx_req_i, cpu_tx_port_i, cpu_tx_en_i : in std_logic := '0';
        cpu_txd_i : in std_logic_vector(3 downto 0) := x"0";
        cpu_tx_grant_o : out std_logic := '0'
    );
end entity;

architecture rtl of s16_ethernet_bridge is
    subtype nibble is std_logic_vector(3 downto 0);
    type nibbles is array (0 to 2) of nibble;
    constant capacity : positive := 2*MAX_FRAME_BYTES;
    subtype address is natural range 0 to capacity-1;
    type lengths is array (0 to 5) of natural range 0 to capacity;
    type masks is array (0 to 5) of std_logic_vector(0 to 2);
    type read_matrix is array (0 to 5, 0 to 2) of nibble;
    type addresses is array (0 to 2) of address;
    signal read_index : addresses;
    signal mii : std_logic;
    signal rx, tx : nibbles;
    signal dv, er, tx_en : std_logic_vector(0 to 2);
    signal publish : std_logic_vector(0 to 5);
    signal newer : std_logic_vector(0 to 5);
    signal route, pending, done : masks := (others => (others => '0'));
    signal length : lengths;
    signal read_data : read_matrix;
    type stamps is array (0 to 5) of std_logic_vector(78 downto 0);
    signal slot_stamp : stamps;
    signal grant : std_logic_vector(0 to 2);
    signal a_en, b_en : std_logic;
    signal a_data, b_data : nibble;

    function wire_order(mac : std_logic_vector(47 downto 0)) return std_logic_vector is
        variable result : std_logic_vector(47 downto 0);
    begin
        for i in 0 to 5 loop
            result(8*i+7 downto 8*i) := mac(8*i+3 downto 8*i) & mac(8*i+7 downto 8*i+4);
        end loop;
        return result;
    end function;
begin
    assert MAX_FRAME_BYTES >= 64 severity failure;
    a_en <= cpu_tx_en_i when grant(0) = '1' else tx_en(0);
    b_en <= cpu_tx_en_i when grant(1) = '1' else tx_en(1);
    a_data <= cpu_txd_i when grant(0) = '1' else tx(0);
    b_data <= cpu_txd_i when grant(1) = '1' else tx(1);
    cpu_tx_grant_o <= grant(0) or grant(1);
    port_a : entity work.s16_rmii_port_a
        port map (ref_clk, reset_n, a_crs_dv, a_rx_er, a_rxd, a_tx_en, a_txd,
                  mii, a_en, a_data, dv(0), er(0), rx(0), rx_sfd_o(0));
    port_b : entity work.s16_rmii_port_a
        port map (ref_clk, reset_n, b_crs_dv, b_rx_er, b_rxd, b_tx_en, b_txd,
                  open, b_en, b_data, dv(1), er(1), rx(1), rx_sfd_o(1));
    endpoint_clk <= mii;
    dv(2) <= endpoint_tx_en;
    er(2) <= '0';
    rx(2) <= endpoint_txd;
    endpoint_rx_er <= '0';
    -- Present RX data before the endpoint's sampling edge, as the physical
    -- adapters do. Do not depend on delta ordering of the exported clock.
    process(mii, reset_n)
    begin
        if reset_n = '0' then
            endpoint_rx_dv <= '0';
            endpoint_rxd <= x"0";
        elsif falling_edge(mii) then
            endpoint_rx_dv <= tx_en(2);
            endpoint_rxd <= tx(2);
        end if;
    end process;

    ingress : for src in 0 to 2 generate
        type rx_state is (preamble, body_data, discard);
        signal state : rx_state;
        signal previous : nibble;
        signal count : natural range 0 to capacity;
        signal write_addr : address;
        signal write_en, failed : std_logic;
        signal crc : t_crc32;
        signal dest : std_logic_vector(47 downto 0);
        signal bank : integer range 0 to 1;
        signal next_bank : integer range 0 to 1;
        signal queued : std_logic_vector(0 to 1);
    begin
        write_addr <= count when count < capacity else 0;
        write_en <= '1' when state = body_data and dv(src) = '1' and count < capacity else '0';

        process(mii, reset_n)
            variable chosen : integer range 0 to 1;
        begin
            if reset_n = '0' then
                state <= preamble;
                previous <= x"0";
                queued <= "00";
                next_bank <= 0;
                overflow_o(src) <= '0';
                invalid_o(src) <= '0';
                count <= 0;
            elsif rising_edge(mii) then
                queued <= "00";
                overflow_o(src) <= '0';
                invalid_o(src) <= '0';
                previous <= rx(src) when dv(src) = '1' else x"0";
                case state is
                    when preamble =>
                        if dv(src) = '1' and previous = x"5" and rx(src) = x"d" then
                            chosen := next_bank;
                            if pending(2*src+chosen) /= "000" then chosen := 1-chosen; end if;
                            if pending(2*src+chosen) /= "000" then
                                overflow_o(src) <= '1';
                                state <= discard;
                            else
                                bank <= chosen;
                                state <= body_data;
                                count <= 0;
                                failed <= er(src);
                                crc <= (others => '1');
                            end if;
                        end if;
                    when body_data =>
                        if dv(src) = '1' then
                            if count = capacity then
                                invalid_o(src) <= '1';
                                state <= discard;
                            else
                                count <= count+1;
                                failed <= failed or er(src);
                                crc <= update_crc32(crc, rx(src));
                                if count < 12 then dest <= dest(43 downto 0) & rx(src); end if;
                            end if;
                        else
                            state <= preamble;
                            if count >= 128 and count mod 2 = 0 and failed = '0' and crc = CRC32_POSTINVERT_MAGIC then
                                queued(bank) <= '1';
                                next_bank <= 1-bank;
                            else
                                invalid_o(src) <= '1';
                            end if;
                        end if;
                    when discard =>
                        if dv(src) = '0' then state <= preamble; end if;
                end case;
            end if;
        end process;

        banks : for slot in 0 to 1 generate
          constant entry : natural := 2*src+slot;
        begin
          publish(entry) <= queued(slot);
          newer(entry) <= '1' when next_bank /= slot else '0';
          external_stamp : if src < 2 generate
              process(mii)
              begin
                  if rising_edge(mii) and state = body_data and dv(src) = '0' and bank = slot then
                      slot_stamp(entry) <= rx_stamps_i(79*src+78 downto 79*src);
                  end if;
              end process;
          else generate
              slot_stamp(entry) <= (others => '0');
          end generate;
          process(mii, reset_n)
          begin
            if reset_n = '0' then
                pending(entry) <= "000";
            elsif rising_edge(mii) then
                pending(entry) <= pending(entry) and not done(entry);
                if publish(entry) = '1' then
                    pending(entry) <= route(entry);
                end if;
            end if;
          end process;
          process(mii)
          begin
            if rising_edge(mii) then
                if state = body_data and dv(src) = '0' and bank = slot then
                    if src = 2 then route(entry) <= "110";
                    elsif dest = wire_order(LOCAL_MAC) then route(entry) <= "001";
                    elsif src = 0 then route(entry) <= "01" & dest(44);
                    else route(entry) <= "10" & dest(44); end if;
                    length(entry) <= count;
                end if;
            end if;
          end process;
          copies : for dst in 0 to 2 generate
            copy : if src /= dst generate
                type frame_ram is array (address) of nibble;
                signal ram : frame_ram;
            begin
                process(mii)
                begin
                    if rising_edge(mii) then
                        if write_en = '1' and bank = slot then ram(write_addr) <= rx(src); end if;
                    end if;
                end process;
                process(mii)
                begin
                    if rising_edge(mii) then
                        read_data(entry,dst) <= ram(read_index(dst));
                    end if;
                end process;
            end generate;
            diagonal : if src = dst generate
                read_data(entry,dst) <= x"0";
            end generate;
        end generate;
        end generate;
    end generate;

    egress : for dst in 0 to 2 generate
        type tx_state is (idle, preamble, body_data, interframe, cpu);
        signal state : tx_state;
        signal source, next_first : natural range 0 to 5;
        signal completed : std_logic_vector(0 to 5);
        signal phase_count : natural range 0 to 23;
        signal remaining : natural range 0 to capacity;
        signal index : address;
    begin
        read_index(dst) <= index;
        grant(dst) <= '1' when state = cpu else '0';
        internal : if dst = 2 generate
            endpoint_stamp_o <= slot_stamp(source);
            endpoint_port_o <= '0' when source < 2 else '1';
            endpoint_bytes_o <= length(source)/2;
        end generate;
        completion : for src in 0 to 5 generate
            done(src)(dst) <= completed(src);
        end generate;
        process(mii, reset_n)
            variable candidate : natural range 0 to 5;
            variable eligible, from_cursor, choices : std_logic_vector(0 to 5);
        begin
            if reset_n = '0' then
                state <= idle;
                tx_en(dst) <= '0';
                tx(dst) <= x"0";
                next_first <= 0;
                index <= 0;
                completed <= (others => '0');
            elsif rising_edge(mii) then
                tx_en(dst) <= '0';
                completed <= (others => '0');
                case state is
                    when idle =>
                        if ((dst = 0 and cpu_tx_port_i = '0') or (dst = 1 and cpu_tx_port_i = '1')) and cpu_tx_req_i = '1' then
                            state <= cpu;
                        else
                            -- Evaluate fixed slot pairs in parallel. Start at the
                            -- cursor, wrapping only when no eligible slot follows it.
                            for slot in 0 to 5 loop
                                eligible(slot) := pending(slot)(dst) and
                                    not (newer(slot) and pending(2*(slot/2)+1-slot mod 2)(dst));
                                from_cursor(slot) := '0';
                                if slot >= next_first then from_cursor(slot) := eligible(slot); end if;
                            end loop;
                            if from_cursor /= "000000" then choices := from_cursor;
                            else choices := eligible;
                            end if;
                            if choices /= "000000" then
                                candidate := 0;
                                for slot in 5 downto 0 loop
                                    if choices(slot) = '1' then candidate := slot; end if;
                                end loop;
                                source <= candidate;
                                if candidate = 5 then next_first <= 0; else next_first <= candidate+1; end if;
                                phase_count <= 0;
                                index <= 0;
                                state <= preamble;
                            end if;
                        end if;
                    when cpu =>
                        if cpu_tx_req_i = '0' then
                            phase_count <= 0;
                            state <= interframe;
                        end if;
                    when preamble =>
                        tx_en(dst) <= '1';
                        tx(dst) <= x"5";
                        if phase_count = 0 then remaining <= length(source); end if;
                        if phase_count = 15 then
                            tx(dst) <= x"d";
                            index <= 1;
                            state <= body_data;
                        else
                            phase_count <= phase_count+1;
                        end if;
                    when body_data =>
                        tx_en(dst) <= '1';
                        tx(dst) <= read_data(source,dst);
                        if remaining = 1 then
                            completed(source) <= '1';
                            phase_count <= 0;
                            state <= interframe;
                        else
                            remaining <= remaining-1;
                            if index < capacity-1 then index <= index+1; end if;
                        end if;
                    when interframe =>
                        if phase_count = 23 then state <= idle;
                        else phase_count <= phase_count+1; end if;
                end case;
            end if;
        end process;
    end generate;
end architecture;
