use work.audioclks_pkg.all;
use work.system_cfg_pkg.all;

package s16_endpoint_profile is
    function endpoint_config(software_ptp : boolean; raw_rmii : boolean := false; cs2000 : boolean := false) return t_global_system_cfg;
end package;

package body s16_endpoint_profile is
    function endpoint_config(software_ptp : boolean; raw_rmii : boolean := false; cs2000 : boolean := false) return t_global_system_cfg is
        variable c : t_global_system_cfg := global_system_cfg_x32;
    begin
        c.PTP_IN_SOFTWARE := software_ptp;
        c.PHY_CONFIG.NETWORK_CONFIG := std_mii_cfg;
        if raw_rmii then
            c.PHY_CONFIG.NETWORK_CONFIG := std_rmii_cfg;
            c.STATIC_PTP_CONFIG := false; -- Exercise the bench's explicit servo settings.
        end if;
        c.AUDIO_CONFIG.USE_PARALLEL_INTERFACE := true;
        c.AUDIO_CONFIG.TX_AD_CFG := (8, 128, 16, 1, tdm8_adc_config);
        c.AUDIO_CONFIG.RX_DA_CFG := (8, 256, 8, 1, tdm8_dac_config);
        if cs2000 then return with_ext_pll_mclk(c); end if;
        return c;
    end function;
end package body;
