# Frequencies of the host fixture, not S16 PCB constraints. No IO delays.
create_clock -name sys -period 10 [get_ports sys_clk_125MHz_i]
create_clock -name ctrl -period 10 [get_ports clk_mcu_i]
create_clock -name enet -period 40 [get_ports enet_clk_i]
create_clock -name mac_rx -period 40 [get_ports mii_rx_clock_i]
create_clock -name mac_tx -period 40 [get_ports mii_tx_clock_i]
create_clock -name stamp_rx -period 40 [get_ports phy_mii_rx_clk_in]
create_clock -name stamp_tx -period 40 [get_ports phy_mii_tx_clk_in]
