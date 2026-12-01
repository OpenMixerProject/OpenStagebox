library ieee;
use ieee.std_logic_1164.all;

-- Qualifies the PCM adapter only; never gates clocks or generates timestamps.
-- All inputs other than reset_n_i must already be in the aes67_top sys_clk domain.
entity s16_pcm_clock_gate is
    port (
        sys_clk_i              : in  std_logic;
        reset_n_i              : in  std_logic;
        fsclk_50_i             : in  std_logic;
        mac_link_up_i          : in  std_logic;
        ptp_is_follower_i      : in  std_logic;
        ptp_configured_i       : in  std_logic;
        ptp_servo_locked_i     : in  std_logic;
        ptp_parent_fresh_i     : in  std_logic;
        audio_phase_locked_i   : in  std_logic;
        pcm_armed_o            : out std_logic
    );
end entity;

architecture rtl of s16_pcm_clock_gate is
    signal qualified, armed, prev_fs : std_logic := '0';
begin
    qualified <= '1' when mac_link_up_i = '1' and ptp_is_follower_i = '1' and
                          ptp_configured_i = '1' and ptp_servo_locked_i = '1' and
                          ptp_parent_fresh_i = '1' and audio_phase_locked_i = '1'
                 else '0';
    pcm_armed_o <= armed and qualified and reset_n_i;

    process (sys_clk_i, reset_n_i)
    begin
        if reset_n_i = '0' then
            armed   <= '0';
            prev_fs <= '0';
        elsif rising_edge(sys_clk_i) then
            prev_fs <= fsclk_50_i;
            if qualified = '0' then
                armed <= '0';
            elsif prev_fs = '1' and fsclk_50_i = '0' then
                -- Leave the adapter half a frame to prepare the next fsclk_tdm rise.
                armed <= '1';
            end if;
        end if;
    end process;
end architecture;
