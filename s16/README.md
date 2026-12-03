# S16 controller

MCU firmware for the Behringer S16 (Spartan P0AJA board) running either the
OpenAudioFPGA `s16_spartan` (AES67) or `s16_spartan_aes50` (AES50 cascade)
image: [controller and build instructions](controller/README.md).

For the ECP5 edition, see the [Lattice board evidence and port status](lattice-research.md). The Spartan controller binary is not a Lattice build.

## AES50 cascade

Connect console AES50 → S16 **A**, then S16 **B** → next stagebox **A**. Use a
48 kHz console clock and the shielded cabling specified in the
[S16 manual](https://www.markertek.com/Attachments/Manuals/Behringer/S16-Manual.pdf)
§4.2. The console sees local inputs on 1–16, the second box on 17–32, and the
third on 33–48. All 48 console returns continue to the next box unchanged.

To select which returns feed the eight XLRs, hold **CONFIG** for two seconds
and release. Turn the encoder to choose a bank (`1-8`, `09-16`, `17-24`,
`25-32`, `33-40`, or `41-48`), then press the encoder to apply. Press CONFIG
again or wait 30 seconds to cancel. The bank is not saved to flash; after a
reset, the XLRs return to channels 1–8. Changing the bank affects only the
local XLRs, not cascade routing.
Local gain/phantom still work; there is no splitter mode or AES70 on AES50.

## macOS AES67 bench

Use an S16 already running the matching AES67 MCU firmware and FPGA image.
Connect **Port A only** to a wired Mac adapter, directly or through an isolated
switch. Do not run this grandmaster on a production audio network. The scripts
below neither flash the S16 nor change Mac network settings.

From the OpenStagebox root, build the pinned Taktwerk revision with Core Audio
support, then start it using the wired interface shown by
`networksetup -listallhardwareports`. Both sides need IPv4; on a direct cable
without DHCP, wait for both to get `169.254.x.y` addresses.

```sh
bash s16/taktwerk-bench.sh --build
bash s16/taktwerk-bench.sh en3  # replace with your active wired interface
```

The launcher starts the Taktwerk UI at <http://127.0.0.1:7788/> and a PTPv2
domain-0 grandmaster. In another terminal, check that `master_active` is true,
`syncs_sent` increases and `delay_resps_sent` increases once the S16 starts
exchanging timing packets. A Delay_Resp is not proof of follower lock. Check
that the S16 line outputs come out of mute before evaluating return audio.
The separate Taktwerk PTP monitor can report “Address already in use” in
master mode on macOS; check the grandmaster's own counters at `/ptp`.

```sh
curl -fsS http://127.0.0.1:7788/ptp
curl -fsS http://127.0.0.1:7788/streams/discovered
```

Subscribe to the **S16-xxxx 1–8** and **S16-xxxx 9–16** SAP streams in the UI.
If necessary, subscribe manually using each multicast group from the discovery
response, port 5004, and 8 channels. Check that both RX packet counters increase.
For return to XLR outputs 1–8, use the following **8-channel** stream (48 kHz,
L24, 1 ms; not the ten-channel experimental board-test stream):

```sh
curl -fsS http://127.0.0.1:7788/streams/tx/start \
  -H 'Content-Type: application/json' \
  -d '{"group":"239.69.83.16","port":5004,"channels":8}'
```

The launcher defaults to headless operation: RX counts packets without playing
them, and TX sends silence. To carry audio, restart with `TAKTWERK_AUDIO=cpal`
and set `TAKTWERK_AUDIO_IN` (Mac → S16) and `TAKTWERK_AUDIO_OUT` (S16 → Mac) to
devices that can open an 8-channel, 48 kHz stream. Check Audio MIDI Setup first;
BlackHole 2ch is insufficient. Test one 8-channel capture bank at a time with
a single output device: Taktwerk opens each subscription on the same device,
not on a different channel bank. Avoid using the same loopback channels for
capture and playback unless you intend to make a feedback loop. Check the log
for CPAL errors; packet flow alone does not prove the audio device opened.

## AES70 preamp control

Run `dns-sd -B _oca._udp local.` to find the S16 on the bench, or use its IPv4
address. Use Python 3.8 or newer; there are no package dependencies.

```sh
python3 s16/s16-preamp.py S16-xxxx.local status
python3 s16/s16-preamp.py S16-xxxx.local gain 7 12
python3 s16/s16-preamp.py S16-xxxx.local phantom 7 off
```

`status 7` reads one input. Gain is a firmware step (0–19), not dB. To enable
48 V, check the connected equipment first, then use `phantom 7 on --confirm-48v`.
The CLI shows desired and firmware-applied values separately; an applied value
can lag, particularly on phantom enable, and is not analog hardware readback.
Run `status` again to recheck it. The device accepts one UDP controller session
at a time, so don't run the CLI alongside a different AES70 controller.
