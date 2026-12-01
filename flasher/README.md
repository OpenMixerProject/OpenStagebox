# S16/S32 USB flasher

This Python CLI installs stock Behringer v3.1 firmware over the stagebox's USB service port. It uses the stock updater's USB product IDs and the `FW` prefix in USB string descriptor #4; it does not read the silicon IDs directly.

| USB VID:PID | Model | FPGA image selected | MCU image selected |
| --- | --- | --- | --- |
| `1397:00d2` | S16 | Xilinx | S16 v3.1 |
| `1397:00f6` | S16 | Lattice | S16 v3.1 |
| `1397:00d6` | S32 | Xilinx | S32 v3.1 |
| `1397:00f7` | S32 | Lattice | S32 v3.1 |

## Requirements

Use Python 3.10 or newer. The flasher uses only Python's standard library and the operating system's USB APIs. There are no pip packages, Homebrew installs, or replacement drivers.

- **Windows:** use the normal Windows USB HID driver. Do not replace it with WinUSB or a Zadig driver.
- **macOS:** approve the USB accessory connection if prompted. If IOKit denies access to the stagebox, try with `sudo` and the full path to your Python interpreter.
- **Linux:** give your user read/write access to the stagebox's `/dev/bus/usb` device via a local udev rule for its VID/PID, or use `sudo`. The HID interface is claimed only for a matched update.

Run the commands below from the OpenStagebox repository root. Use `python3` on macOS/Linux if `python` isn't available.

## Identify, check, then flash

1. Download the stock v3.1 package for your model from Behringer. Supported inputs are the original ZIP or its unmodified `Behringer_S16_Firmware_3.1-20240812.exe` or `Behringer_S32_Firmware_3.1-20250714.exe`. The flasher checks the EXE's SHA-256 before reading any payload; it does not run the EXE. Custom images and other versions are not supported.
2. Disconnect other stageboxes. For **S16**, hold **CONFIG** during power-on. For **S32**, connect USB before powering it on. Use a direct USB connection and keep power and the cable connected while programming.
3. Identify the target and check the package without writing:

   ```sh
   python flasher/stagebox_flash.py identify
   python flasher/stagebox_flash.py check path/to/stock-v3.1.zip
   ```

4. When ready to write, run:

   ```sh
   python flasher/stagebox_flash.py flash path/to/stock-v3.1.zip
   ```

`flash` independently repeats all checks before programming. There is no force or FPGA override. The flasher writes the FPGA first and requires each page to be acknowledged before proceeding; only then does it write the MCU. A transfer error stops the update without sending restart. There is no rollback: an interrupted update can leave partial firmware. Re-enter bootloader mode before retrying. After success, verify that the stagebox boots normally; a restart request is not proof of boot or of independent flash readback.

## Verification status

The report streams were compared offline against both stock updater binaries for all four USB IDs. The only deliberate byte difference is in the last FPGA page: bytes beyond the declared image length are zero-padded instead of copied from the next array in the updater, and the page checksum reflects that padding. Live USB programming and normal boot still need hardware validation on all three operating systems.

Run the offline tests without loading any site packages: `python -BS -m unittest discover -s flasher -v`.
