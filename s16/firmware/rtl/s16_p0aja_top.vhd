library ieee;
use ieee.std_logic_1164.all;

-- XC3S1400A-4FTG256C candidate, NOT a pin/voltage constraint set.
-- Default-off profiles deliberately leave contested or unverified pads at Z.
entity s16_p0aja_top is
    generic (
        ENABLE_RMII_PADS : boolean := false;
        ENABLE_CONVERTER_PADS : boolean := false;
        ENABLE_MCU_WIRE : boolean := false;
        ENABLE_UNDISCIPLINED_AUDIO : boolean := false;
        PHY_RESET_CYCLES : positive := 1_500_000; -- 30 ms at nominal RMII REF_CLK
        AUDIO_LEASE_CYCLES : natural := 0; -- no renewal required
        LOCAL_MAC : std_logic_vector(47 downto 0) := x"020000000011";
        LOCAL_IP : std_logic_vector(31 downto 0) := x"c0a80111";
        ENABLE_CS2000_PROBE : boolean := false;
        ENABLE_PREAMP_CARD_PADS : boolean := false
    );
    port (
        fpgaclk : in std_logic;
        a_crs_dv, a_rx_er, b_crs_dv, b_rx_er : in std_logic;
        a_rxd, b_rxd : in std_logic_vector(1 downto 0);
        a_tx_en, b_tx_en, a_clkin, b_clkin, phy_reset_n : out std_logic;
        a_txd, b_txd : out std_logic_vector(1 downto 0);
        mcu_pa5_i, mcu_pa7_i, mcu_pc0_i, mcu_pc1_i : in std_logic;
        mcu_pa6_io : inout std_logic;
        ad_data : in std_logic_vector(1 downto 0);
        ad_mclk, ad_bclk, ad_fsync, da_mclk, da_bclk, da_fsync, da_data0 : out std_logic;
        pll_return_i : in std_logic := '0';
        pll_ref_o, pll_cs_n_o, pll_sck_o, pll_din_o : out std_logic;
        mcu_pa2_i : in std_logic := '1';
        ad_tx_o, ad_reset_n_o : out std_logic
    );
end entity;

architecture xilinx of s16_p0aja_top is
    component DCM_SP is
        generic (CLKFX_MULTIPLY : integer := 4; CLKFX_DIVIDE : integer := 1;
                 CLKIN_PERIOD : real := 0.0; CLK_FEEDBACK : string := "NONE");
        port (CLKIN, CLKFB, RST, DSSEN, PSCLK, PSEN, PSINCDEC : in std_logic;
              CLKFX, LOCKED : out std_logic);
    end component;
    component BUFG is
        port (I : in std_logic; O : out std_logic);
    end component;
    component ODDR2 is
        port (C0, C1, CE, D0, D1, R, S : in std_logic; Q : out std_logic);
    end component;
    signal startup : std_logic_vector(7 downto 0) := (others => '0');
    signal dcm_reset, fx100, fx50, locked100, locked50, sys, rmii, rmii_n, clocks_ok : std_logic;
    signal clk_a, clk_b, en_a, en_b, phy_reset, bclk, fs, dac, miso, miso_oe : std_logic;
    signal tx_a, tx_b : std_logic_vector(1 downto 0);
    signal pll_ref, pll_cs_n, pll_sck, pll_din : std_logic;
    constant converters : boolean := ENABLE_CONVERTER_PADS and not ENABLE_CS2000_PROBE;
    constant cards : boolean := ENABLE_PREAMP_CARD_PADS and ENABLE_MCU_WIRE and not ENABLE_CS2000_PROBE;
    signal card_ready : std_logic;
begin
    -- The 16 MHz fitted frequency is a candidate, not established by the
    -- stock 25/8 ratio. Both synthesized domains depend on this assumption.
    process(fpgaclk)
    begin
        if rising_edge(fpgaclk) then startup <= startup(6 downto 0) & '1'; end if;
    end process;
    dcm_reset <= not startup(7);
    system_dcm : DCM_SP generic map (25, 4, 62.5, "NONE")
        port map (fpgaclk, '0', dcm_reset, '0', '0', '0', '0', fx100, locked100);
    phy_dcm : DCM_SP generic map (25, 8, 62.5, "NONE")
        port map (fpgaclk, '0', dcm_reset, '0', '0', '0', '0', fx50, locked50);
    sys_buf : BUFG port map (fx100, sys);
    ref_buf : BUFG port map (fx50, rmii);
    clocks_ok <= locked100 and locked50;
    rmii_n <= not rmii;
    port_a_clock : ODDR2 port map (rmii, rmii_n, '1', '1', '0', '0', '0', clk_a);
    port_b_clock : ODDR2 port map (rmii, rmii_n, '1', '1', '0', '0', '0', clk_b);

    logic : entity work.s16_p0aja_core
        generic map (ENABLE_MCU_WIRE, ENABLE_UNDISCIPLINED_AUDIO and ENABLE_CONVERTER_PADS and ENABLE_RMII_PADS,
                     PHY_RESET_CYCLES, AUDIO_LEASE_CYCLES, LOCAL_MAC, LOCAL_IP, ENABLE_CS2000_PROBE, cards)
        port map (sys, rmii, clocks_ok, a_crs_dv, a_rx_er, b_crs_dv, b_rx_er, a_rxd, b_rxd,
                  en_a, en_b, phy_reset, tx_a, tx_b, mcu_pa5_i, mcu_pa7_i, mcu_pc0_i, mcu_pc1_i,
                  miso, miso_oe, ad_data, bclk, fs, dac,
                  pll_return_i, pll_ref, pll_cs_n, pll_sck, pll_din, card_ready);

    -- P11 -> C6 is a non-inverting wire in stock. Idle the card-side UART
    -- while holding the AVR reset low; neither output is owned without opt-in.
    ad_tx_o <= 'Z' when not cards else mcu_pa2_i when card_ready = '1' else '1';
    ad_reset_n_o <= card_ready when cards else 'Z';

    pll_ref_o <= pll_ref when ENABLE_CS2000_PROBE and clocks_ok = '1' else 'Z';
    pll_cs_n_o <= pll_cs_n when ENABLE_CS2000_PROBE else 'Z';
    pll_sck_o <= pll_sck when ENABLE_CS2000_PROBE and clocks_ok = '1' else 'Z';
    pll_din_o <= pll_din when ENABLE_CS2000_PROBE and clocks_ok = '1' else 'Z';

    a_clkin <= clk_a when ENABLE_RMII_PADS else 'Z';
    b_clkin <= clk_b when ENABLE_RMII_PADS else 'Z';
    a_tx_en <= en_a when ENABLE_RMII_PADS else 'Z';
    b_tx_en <= en_b when ENABLE_RMII_PADS else 'Z';
    a_txd <= tx_a when ENABLE_RMII_PADS else "ZZ";
    b_txd <= tx_b when ENABLE_RMII_PADS else "ZZ";
    phy_reset_n <= phy_reset when ENABLE_RMII_PADS else 'Z';
    mcu_pa6_io <= miso when ENABLE_MCU_WIRE and clocks_ok = '1' and miso_oe = '1' else 'Z';

    -- Stock C4 (ADC MCLK), A5 (ADC BCLK) and K3 (DAC MCLK) share one driver.
    ad_mclk <= bclk when converters and clocks_ok = '1' else 'Z';
    ad_bclk <= bclk when converters and clocks_ok = '1' else 'Z';
    da_mclk <= bclk when converters and clocks_ok = '1' else 'Z';
    ad_fsync <= fs when converters and clocks_ok = '1' else 'Z';
    -- K1 is separately registered in stock; this BCLK remains a candidate.
    da_bclk <= bclk when converters and clocks_ok = '1' else 'Z';
    da_fsync <= fs when converters and clocks_ok = '1' else 'Z';
    da_data0 <= dac when converters and clocks_ok = '1' else 'Z';
end architecture;
