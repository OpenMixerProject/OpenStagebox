library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity tb_s16_phc_rate is end entity;

architecture test of tb_s16_phc_rate is
    signal clk : std_logic := '0';
    signal done : std_logic_vector(0 to 1) := "00";
begin
    clk <= not clk after 5 ns;

    both_signs : for i in done'range generate
        constant POLARITY : integer := 1 - 2*i;
        signal reset_n : std_logic := '0';
        signal rate : signed(19 downto 0) := (others => '0');
        signal nsec : unsigned(29 downto 0);
    begin
        dut : entity work.wallclock_time
            generic map (increment_interval => 10, sys_clk_hz => 100_000_000)
            port map (clk, reset_n, rate, '0', '0', '0', (others => '0'), (others => '0'), nsec, open, open, open);

        process
            procedure check_rate(ppb : integer; window : time; tolerance : natural) is
                variable start_ns, extra_ns : integer;
            begin
                rate <= to_signed(ppb, rate'length);
                wait for 100 us;
                start_ns := to_integer(nsec);
                wait for window;
                extra_ns := to_integer(nsec) - start_ns - window / 1 ns;
                assert abs(extra_ns - ppb / (1 sec / window)) <= tolerance
                    report "PHC rate " & integer'image(ppb) & " ppb added " & integer'image(extra_ns) &
                           " ns over " & time'image(window) severity error;
            end procedure;
        begin
            wait until falling_edge(clk);
            reset_n <= '1';
            -- Keep the first command for exactly 2.1 ms, then change sign.
            -- Without the pipeline fix the +16022 leg gains 16 ns, not ~32 ns.
            check_rate(-POLARITY * 9386, 2 ms, 4);
            check_rate(POLARITY * 16022, 2 ms, 4);
            check_rate(POLARITY * 500000, 1 ms, 3);
            check_rate(0, 1 ms, 0);
            done(i) <= '1';
            wait;
        end process;
    end generate;

    process
    begin
        wait until done = "11";
        report "PASS: PHC signed rate changes, steady rate and return to nominal";
        std.env.finish;
    end process;
end architecture;
