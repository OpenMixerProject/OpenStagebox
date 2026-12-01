library ieee;
use ieee.std_logic_1164.all;

-- Port A datapath only: externally established 100 Mb/s full duplex.
-- All data moves relative to one continuously running 50 MHz reference.
entity s16_rmii_port_a is
    port (
        ref_clk, reset_n : in std_logic;
        rmii_crs_dv, rmii_rx_er : in std_logic;
        rmii_rxd : in std_logic_vector(1 downto 0);
        rmii_tx_en : out std_logic;
        rmii_txd : out std_logic_vector(1 downto 0);

        -- Connect to the pinned core's 100 Mb/s MII boundary in both directions.
        mii_clk : out std_logic;
        mii_tx_en : in std_logic;
        mii_txd : in std_logic_vector(3 downto 0);
        mii_rx_dv, mii_rx_er : out std_logic;
        mii_rxd : out std_logic_vector(3 downto 0);
        rx_sfd_o : out std_logic := '0'
    );
end entity;

architecture rtl of s16_rmii_port_a is
    type dibit is record
        data : std_logic_vector(1 downto 0);
        dv, er : std_logic;
    end record;
    type dibits is array (0 to 4) of dibit;
    type rx_state is (seek_sfd, sfd_high, receive_frame);
    signal history : dibits;
    signal state : rx_state;
    signal phase : std_logic;
    signal tx_high : std_logic_vector(1 downto 0);
    signal tx_valid : std_logic;
    signal rx_offset : natural range 0 to 1;
    signal sfd_seen : std_logic;

    function sfd_at(h : dibits; i : natural) return boolean is
    begin
        -- D5, LSB first. Ignore carrier-only 00s and shortened preamble.
        return h(i) = ("11", '1', '0') and h(i+1) = ("01", '1', '0')
            and h(i+2) = ("01", '1', '0') and h(i+3) = ("01", '1', '0');
    end function;
begin
    mii_clk <= phase;

    process (ref_clk, reset_n)
        variable lo, hi : dibit;
    begin
        if reset_n = '0' then
            phase <= '0';
            rmii_tx_en <= '0';
            rmii_txd <= "00";
            tx_high <= "00";
            tx_valid <= '0';
            history <= (others => ("00", '0', '0'));
            state <= seek_sfd;
            rx_offset <= 0;
            rx_sfd_o <= '0';
            sfd_seen <= '0';
            mii_rx_dv <= '0';
            mii_rx_er <= '0';
            mii_rxd <= x"0";
        elsif rising_edge(ref_clk) then
            phase <= not phase;
            -- Observe the final D5 dibit on the same REF_CLK edge as the PHY
            -- receive data, before alignment/look-ahead delays in MII.
            if state = receive_frame then sfd_seen <= '0'; end if;
            if state = seek_sfd and sfd_seen = '0' and
                sfd_at(dibit'(rmii_rxd, rmii_crs_dv, rmii_rx_er) & history(0 to 3), 0) then
                rx_sfd_o <= not rx_sfd_o;
                sfd_seen <= '1';
            end if;
            history <= dibit'(rmii_rxd, rmii_crs_dv, rmii_rx_er) & history(0 to 3);
            if phase = '1' then
                -- MII launched its nibble on the preceding REF_CLK edge.
                rmii_tx_en <= mii_tx_en;
                rmii_txd <= mii_txd(1 downto 0);
                tx_valid <= mii_tx_en;
                tx_high <= mii_txd(3 downto 2);

                -- Set up for the next rising MII edge. Use one of two sample
                -- offsets per frame so Ethernet SFD, not the divider, sets
                -- dibit alignment. MAC only needs D5, not the preamble.
                mii_rx_dv <= '0';
                mii_rx_er <= '0';
                case state is
                    when seek_sfd =>
                        if sfd_at(history, 0) or sfd_at(history, 1) then
                            rx_offset <= 0;
                            if sfd_at(history, 1) then rx_offset <= 1; end if;
                            mii_rxd <= x"5";
                            mii_rx_dv <= '1';
                            state <= sfd_high;
                        end if;
                    when sfd_high =>
                        mii_rxd <= x"d";
                        mii_rx_dv <= '1';
                        state <= receive_frame;
                    when receive_frame =>
                        hi := history(2+rx_offset);
                        lo := history(3+rx_offset);
                        mii_rxd <= hi.data & lo.data;
                        -- After carrier falls, CRS_DV can alternate 0/1
                        -- in a nibble while the PHY drains remaining data.
                        mii_rx_dv <= lo.dv or hi.dv;
                        mii_rx_er <= lo.er or hi.er;
                        if lo.dv = '0' and hi.dv = '0' then state <= seek_sfd; end if;
                end case;
            else
                rmii_tx_en <= tx_valid;
                rmii_txd <= tx_high;
            end if;
        end if;
    end process;
end architecture;
