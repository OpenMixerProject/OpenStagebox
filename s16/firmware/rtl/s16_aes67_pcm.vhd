library ieee;
use ieee.std_logic_1164.all;

-- All inputs are synchronous to the AES67 sys_clk. This is not a converter CDC.
entity s16_aes67_pcm is
    port (
        clk, reset_n, audio_ready : in std_logic;
        fs_tdm, fs_halfduty : in std_logic;

        -- Stagebox-side PCM: channel 1 is in the most significant word.
        capture_valid : in std_logic;
        capture_pcm : in std_logic_vector(383 downto 0);
        playback_pcm : out std_logic_vector(191 downto 0);
        playback_valid, capture_missing : out std_logic;

        -- malarisch/AES67 parallel audio ports: channel 1 is in bits 23:0.
        aes_tx_pcm : out std_logic_vector(383 downto 0);
        aes_rx_pcm : in std_logic_vector(191 downto 0);
        aes_rx_mute : in std_logic_vector(7 downto 0)
    );
end entity;

architecture rtl of s16_aes67_pcm is
    signal fs_tdm_prev, fs_half_prev, pending, rx_frame_started : std_logic;
    signal rx_frame_mute : std_logic_vector(aes_rx_mute'range);
    signal tx_frame : std_logic_vector(383 downto 0);
    signal dac_frame : std_logic_vector(playback_pcm'range);
begin
    aes_tx_pcm <= tx_frame when audio_ready = '1' and pending = '1' else (others => '0');
    playback_pcm <= dac_frame when audio_ready = '1' else (others => '0');

    process (clk, reset_n)
    begin
        if reset_n = '0' then
            fs_tdm_prev <= '0';
            fs_half_prev <= '0';
            pending <= '0';
            rx_frame_started <= '0';
            rx_frame_mute <= (others => '1');
            capture_missing <= '0';
            playback_valid <= '0';
            dac_frame <= (others => '0');
        elsif rising_edge(clk) then
            fs_tdm_prev <= fs_tdm;
            fs_half_prev <= fs_halfduty;
            playback_valid <= '0';
            capture_missing <= '0';

            if audio_ready /= '1' then
                pending <= '0';
                rx_frame_started <= '0';
                dac_frame <= (others => '0');
            else
                if fs_tdm = '1' and fs_tdm_prev = '0' then
                    -- Upstream snapshots the previously staged frame on this edge.
                    capture_missing <= not pending;
                    pending <= '0';
                    -- Pair mute with the scan's media index, not the newer
                    -- index that may already be live by the midpoint.
                    rx_frame_mute <= aes_rx_mute;
                    rx_frame_started <= '1';
                end if;
                if capture_valid = '1' then
                    for c in 0 to 15 loop
                        tx_frame(24*c+23 downto 24*c) <= capture_pcm(383-24*c downto 360-24*c);
                    end loop;
                    pending <= '1';
                end if;

                -- Parallel RX updates channels over successive sys_clk cycles at
                -- FS. At the midpoint all eight words belong to the same frame.
                if fs_halfduty = '0' and fs_half_prev = '1' and rx_frame_started = '1' then
                    for c in 0 to 7 loop
                        if rx_frame_mute(c) = '0' then
                            dac_frame(191-24*c downto 168-24*c) <= aes_rx_pcm(24*c+23 downto 24*c);
                        else
                            dac_frame(191-24*c downto 168-24*c) <= (others => '0');
                        end if;
                    end loop;
                    playback_valid <= '1';
                    rx_frame_started <= '0';
                end if;
            end if;
        end if;
    end process;
end architecture;
