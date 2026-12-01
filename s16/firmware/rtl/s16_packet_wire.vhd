library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- One immutable buffer in each direction. Toggle handshakes transfer buffer
-- ownership and bundled metadata; the data RAMs have separate clock ports.
entity s16_packet_wire is
    port (
        sys_clk, reset_n, ref_clk, mii_clk, net_reset_n : in std_logic;
        bridge_dv : in std_logic;
        bridge_data : in std_logic_vector(3 downto 0);
        bridge_length : in natural range 0 to 1522;
        bridge_port, bridge_drop : in std_logic;
        bridge_stamp : in std_logic_vector(78 downto 0);
        cpu_req, cpu_port, cpu_en : out std_logic;
        cpu_data : out std_logic_vector(3 downto 0);
        cpu_grant, phy_a_en, phy_b_en : in std_logic;
        tx_sfd : out std_logic;
        tx_stamp : in std_logic_vector(78 downto 0);
        rx_valid, rx_last : out std_logic;
        rx_ready : in std_logic;
        rx_data : out std_logic_vector(7 downto 0);
        rx_port, rx_drop : out std_logic;
        rx_stamp : out std_logic_vector(78 downto 0);
        tx_valid, tx_last : in std_logic;
        tx_ready : out std_logic;
        tx_data : in std_logic_vector(7 downto 0);
        tx_port : in std_logic;
        tx_event, tx_event_port : out std_logic;
        tx_event_stamp : out std_logic_vector(78 downto 0)
    );
end entity;

architecture rtl of s16_packet_wire is
    subtype octet is std_logic_vector(7 downto 0);
    subtype addr is natural range 0 to 1517;
    type packet_ram is array (addr) of octet;
    signal rx_ram, tx_ram : packet_ram;
    signal rx_publish, rx_ack, rx_overflow, tx_submit, tx_done : std_logic;
    signal rx_in, rx_back, overflow_in, overflow_back, tx_in, tx_back : std_logic_vector(1 downto 0);
    attribute ASYNC_REG : string;
    attribute ASYNC_REG of rx_in, rx_back, overflow_in, overflow_back, tx_in, tx_back : signal is "TRUE";
    signal overflow_seen, overflow_pending, tx_seen : std_logic;
    signal rx_mii_stamp, tx_mii_stamp : std_logic_vector(78 downto 0);
    signal rx_mii_port, tx_sys_port : std_logic;
    signal rx_size, tx_size : natural range 0 to 1518;
    signal rx_pos, tx_pos, tx_rd_addr : addr;
    signal rx_q, tx_q : octet;
    signal rx_low : std_logic_vector(3 downto 0);
    signal rx_nibble : natural range 0 to 3060;
    signal rx_copy : std_logic;
    type read_state is (idle, fetch, send);
    signal rx_state : read_state;
    type emit_state is (idle, requested, preamble, body_data, checksum, drained, released);
    signal tx_state : emit_state;
    signal tx_nibble : natural range 0 to 3035;
    signal tx_crc : unsigned(31 downto 0);
    signal p_count : natural range 0 to 15;
    signal pad_len : natural range 60 to 1518;
    signal sfd_count : natural range 0 to 32;
    signal active_phy : std_logic;

    function crc_step(c : unsigned(31 downto 0); d : std_logic_vector(3 downto 0)) return unsigned is
        variable v : unsigned(31 downto 0) := c;
    begin
        for i in 0 to 3 loop
            if (v(0) xor d(i)) = '1' then v := shift_right(v,1) xor x"edb88320";
            else v := shift_right(v,1); end if;
        end loop;
        return v;
    end function;
begin
    -- bridge_dv starts with the 16 regenerated preamble/SFD nibbles. The
    -- bridge supplies a CRC-validated length that includes four FCS bytes.
    process(mii_clk, net_reset_n)
    begin
        if net_reset_n = '0' then
            rx_back <= "00"; rx_publish <= '0'; rx_overflow <= '0';
            overflow_back <= "00"; overflow_pending <= '0';
            rx_nibble <= 0; rx_copy <= '0';
        elsif rising_edge(mii_clk) then
            rx_back <= rx_back(0) & rx_ack;
            overflow_back <= overflow_back(0) & overflow_seen;
            -- Coalesce drops while a notification crosses, but never toggle
            -- twice before SYS has seen the first one.
            if overflow_pending = '1' and rx_overflow = overflow_back(1) then
                rx_overflow <= not rx_overflow;
                overflow_pending <= '0';
            end if;
            if bridge_drop = '1' then overflow_pending <= '1'; end if;
            if bridge_dv = '1' then
                if rx_nibble = 0 then
                    rx_copy <= '0';
                    if rx_publish = rx_back(1) and bridge_length >= 64 then
                        rx_copy <= '1';
                        rx_size <= bridge_length-4;
                        rx_mii_port <= bridge_port;
                        rx_mii_stamp <= bridge_stamp;
                    else
                        overflow_pending <= '1';
                    end if;
                end if;
                if rx_nibble mod 2 = 0 then rx_low <= bridge_data; end if;
                if rx_nibble < 3060 then rx_nibble <= rx_nibble+1; end if;
            else
                if rx_copy = '1' then rx_publish <= not rx_publish; end if;
                rx_nibble <= 0;
                rx_copy <= '0';
            end if;
        end if;
    end process;
    process(mii_clk)
    begin
        if rising_edge(mii_clk) and bridge_dv = '1' and rx_copy = '1' and
            rx_nibble >= 17 and rx_nibble < 16+2*rx_size and rx_nibble mod 2 = 1 then
            rx_ram((rx_nibble-16)/2) <= bridge_data & rx_low;
        end if;
    end process;
    process(sys_clk)
    begin
        if rising_edge(sys_clk) then
            rx_q <= rx_ram(rx_pos);
            if tx_valid = '1' and tx_ready = '1' then tx_ram(tx_pos) <= tx_data; end if;
        end if;
    end process;

    rx_valid <= '1' when rx_state = send else '0';
    rx_data <= rx_q;
    rx_last <= '1' when rx_state = send and rx_pos = rx_size-1 else '0';
    rx_port <= rx_mii_port;
    rx_stamp <= rx_mii_stamp;
    tx_ready <= '1' when tx_submit = tx_back(1) and reset_n = '1' else '0';
    process(sys_clk, reset_n)
    begin
        if reset_n = '0' then
            rx_in <= "00"; overflow_in <= "00"; tx_back <= "00";
            rx_ack <= '0'; overflow_seen <= '0'; rx_drop <= '0';
            tx_submit <= '0'; tx_seen <= '0'; tx_event <= '0';
            rx_state <= idle; rx_pos <= 0; tx_pos <= 0;
        elsif rising_edge(sys_clk) then
            rx_in <= rx_in(0) & rx_publish;
            overflow_in <= overflow_in(0) & rx_overflow;
            rx_drop <= overflow_in(1) xor overflow_seen;
            overflow_seen <= overflow_in(1);
            tx_back <= tx_back(0) & tx_done;
            tx_event <= tx_back(1) xor tx_seen;
            tx_seen <= tx_back(1);
            case rx_state is
                when idle =>
                    if rx_in(1) /= rx_ack then rx_pos <= 0; rx_state <= fetch; end if;
                when fetch => rx_state <= send;
                when send =>
                    if rx_ready = '1' then
                        if rx_last = '1' then rx_ack <= rx_in(1); rx_state <= idle;
                        else rx_pos <= rx_pos+1; rx_state <= fetch; end if;
                    end if;
            end case;
            if tx_valid = '1' and tx_ready = '1' then
                if tx_last = '1' then
                    tx_size <= tx_pos+1;
                    tx_sys_port <= tx_port;
                    tx_pos <= 0;
                    tx_submit <= not tx_submit;
                else tx_pos <= tx_pos+1; end if;
            end if;
        end if;
    end process;

    cpu_port <= tx_sys_port;
    cpu_req <= '1' when tx_state = requested or tx_state = preamble or tx_state = body_data or
                       tx_state = checksum or tx_state = drained else '0';
    tx_event_port <= tx_sys_port;
    tx_event_stamp <= tx_mii_stamp;
    tx_rd_addr <= tx_nibble/2;
    process(mii_clk)
    begin
        if falling_edge(mii_clk) then tx_q <= tx_ram(tx_rd_addr); end if;
    end process;
    process(mii_clk, net_reset_n)
        variable d : std_logic_vector(3 downto 0);
    begin
        if net_reset_n = '0' then
            tx_in <= "00"; tx_done <= '0'; tx_state <= idle;
            tx_nibble <= 0; cpu_en <= '0'; cpu_data <= x"0";
            tx_mii_stamp <= (others => '0');
        elsif rising_edge(mii_clk) then
            tx_in <= tx_in(0) & tx_submit;
            cpu_en <= '0';
            case tx_state is
                when idle =>
                    if tx_in(1) /= tx_done then
                        if tx_size < 60 then pad_len <= 60; else pad_len <= tx_size; end if;
                        tx_state <= requested;
                    end if;
                when requested =>
                    if cpu_grant = '1' then
                        p_count <= 0; tx_nibble <= 0; tx_crc <= (others => '1');
                        tx_state <= preamble;
                    end if;
                when preamble =>
                    cpu_en <= '1'; cpu_data <= x"5";
                    if p_count = 15 then cpu_data <= x"d"; tx_state <= body_data;
                    else p_count <= p_count+1; end if;
                when body_data =>
                    d := x"0";
                    if tx_nibble/2 < tx_size then
                        if tx_nibble mod 2 = 0 then d := tx_q(3 downto 0);
                        else d := tx_q(7 downto 4); end if;
                    end if;
                    cpu_en <= '1'; cpu_data <= d;
                    tx_crc <= crc_step(tx_crc,d);
                    if tx_nibble = 2*pad_len-1 then p_count <= 0; tx_state <= checksum;
                    else tx_nibble <= tx_nibble+1; end if;
                when checksum =>
                    cpu_en <= '1'; cpu_data <= std_logic_vector(not tx_crc(3 downto 0));
                    tx_crc <= shift_right(tx_crc,4);
                    if p_count = 7 then tx_state <= drained;
                    else p_count <= p_count+1; end if;
                when drained => tx_state <= released;
                when released =>
                    if cpu_grant = '0' then
                        tx_mii_stamp <= tx_stamp;
                        tx_done <= tx_in(1);
                        tx_state <= idle;
                    end if;
            end case;
        end if;
    end process;

    active_phy <= phy_a_en when tx_sys_port = '0' else phy_b_en;
    process(ref_clk, net_reset_n)
    begin
        if net_reset_n = '0' then
            sfd_count <= 0; tx_sfd <= '0';
        elsif rising_edge(ref_clk) then
            if cpu_grant = '0' then sfd_count <= 0;
            elsif active_phy = '1' and sfd_count < 32 then
                sfd_count <= sfd_count+1;
                if sfd_count = 31 then tx_sfd <= not tx_sfd; end if;
            end if;
        end if;
    end process;
end architecture;
