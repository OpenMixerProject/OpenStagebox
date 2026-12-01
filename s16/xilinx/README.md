# P0AJA FPGA builds

The candidate target is XC3S1400A-4FTG256C, named `xc3s1400a-ft256-4` by ISE. The [pad ledger](p0aja-ports.tsv) matches the top-level ports against the S16 Service Manual V2, vendor package data and the stock route inventory. It is not a pin constraint file. `p0aja-porta-clocks.ucf` contains only clock periods for analysis.

From `s16/`, with the pinned checkout used for [simulation](../README.md#offline-checks):

```sh
out=$(mktemp -d)
bash xilinx/ise-build.sh prepare "$out/s16" "$upstream" full-analysis
bash xilinx/ise-build.sh synth "$out/s16"  # ISE 14.7 xst on PATH
```

Outputs: `design.ngc` and `synth.syr`. `full-analysis` uses `p0aja-full-analysis.xcf` (clock periods and first-stage CDC exceptions only). For the other profiles, run `python3 -B xilinx/ise-test.py "$out/s16"` after `prepare` to check the wrapper; probe and preamp checks need Yosys.

| Profile | External interfaces | ISE flow |
| --- | --- | --- |
| `rmii-only` | Both PHYs | Synthesis; implementation requires a reviewed UCF and matching review record |
| `clock-probe-only` | PHYs, MCU register bus, CS2000 probe | Synthesis only |
| `preamp-only` | PHYs, MCU register bus, input-card TX and reset | Synthesis only |
| `full-analysis` | Full top, including ADC/DAC converter pads; no headphone pads | Synthesis only |

Port A TX launches on falling REF and is sampled on the next rise. Its ideal 10 ns setup and hold windows exclude package and board skew. Port B uses a different launch edge. The shared 256×Fs converter clock alternates 80 ns and 90 ns periods in simulation; its midpoint logic balances duty but does not remove jitter. Check the 5 ns SYS and 10 ns REF half-cycle paths after routing. A period constraint does not cover PHY round trips, converter data, or CDC. Do not use estimated or zero flight times as board I/O constraints.

No stage generates or programs a bitstream.
