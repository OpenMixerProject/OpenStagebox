# P0AJA controller

`make check` builds three offline Cortex-M3 applications and runs the host and Unicorn tests. The default `make` validates the parked application and emits an Intel HEX file for inspection. `make p0aja-preamp` builds the preamp-only application; `make p0aja-aes70` also enables stream routing. Outputs in `build/` are application images, not vendor updater payloads.

Put ARM-capable Clang, `ld.lld`, `llvm-objcopy`, `llvm-nm`, a native C compiler and Make on `PATH`. From `s16/`:

```sh
uv run --no-project --python 3.12 \
    --with unicorn==2.1.4 --with pyelftools==0.32 --with intelhex==2.3.0 \
    make -C controller check
```

The board runtimes share a fixed test profile: `192.168.1.17:65000/UDP`, MAC `02:00:00:00:00:11`, peer `192.168.1.1:50000`. They answer ARP and mDNS queries for `s16.local.` and `S16._oca._udp.local.` The [OCP.1 UDP profile](oca_udp.h) has no authentication; use it only on an isolated link. There is no address conflict detection, persistent provisioning or IGMP membership management.

The application expects an already configured FPGA. PA5/PA7/PA6 are shared with boot flash IC6 (S16 Service Manual V2, p. 7). The driver waits for stable DONE, leaves flash select PA0 pulled high rather than actively driven, and keeps PA6 as an input. DONE alone does not prove the flash has released SO. The application does not drive PROG_B or the separate PB10 analog mute circuit.

Gain objects 1000–1015 accept indices 0–19, not dB. Phantom objects are 1016–1031. Applied readings 1032–1063 report completed UART transmissions, not card acknowledgements. Startup waits for FPGA identity, packet ABI and the `HA01` card marker, then initializes the input cards and requests minimum gain with phantom off. New phantom enables are spaced at least 100 ms apart; a failed bus or UART cannot guarantee that 48 V is off.

In the combined application, set a stream's UDP port before its multicast address; setting address zero disconnects it. Capture uses two eight-channel streams. The eight-channel XLR return uses objects 1066 (address) and 1067 (port). There is no headphone playback endpoint. The monitor objects remain discoverable for compatibility, but neither board application implements their controls. The route writer revokes audio before changing a table and arms again only when the FPGA reports ready and at least one route is enabled. The default lease persists until explicit revoke, reset or loss of readiness. An inactive AES70 session does not mute the device.
