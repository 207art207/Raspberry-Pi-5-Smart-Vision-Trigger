# Smart Vision Trigger

Smart Vision Trigger is event-driven camera recorder for the Raspberry Pi 5
(1 GB, BCM2712 + RP1). The image uses Buildroot `2026.08.2` with `br2-external/`
registered as the `SMARTVISION` external tree. When armed, the C11 daemon
`smartvisiond` saves JPEG photograph and three-second Motion JPEG AVI clip
to `/var/lib/smartvision` on manual trigger or confirmed motion event.

## Key features

- **Camera capture.** `smartvisiond` uses the Video4Linux2 (V4L2) Media Controller
  to find `rp1-cfe` and resolve the IMX219 capture node at runtime. It captures
  640×480 RAW8 through memory-mapped buffers (MMAP), with `SRGGB8_1X8` on the
  media pads and `RGGB` on the capture node.
- **Image processing.** Bilinear debayering reconstructs RGB. The daemon applies
  black-level correction (`BLACK_LEVEL_RAW8 = 16`), fixed white balance and a
  256-entry gamma lookup table. `libjpeg-turbo` encodes each frame. Custom
  RIFF/AVI 1.0 muxer writes the MJPEG clip without an FFmpeg dependency.
- **Motion and distance triggers.** Rising edge from the HC-SR505 passive
  infrared (PIR) sensor opens one-second window. Two valid VL53L0X readings
  below 400 mm start recording. The PIR must return low before another rising
  edge can trigger one. The `smartvision-vl53l0x.dts` Device Tree overlay binds
  the sensor to the kernel's `vl53l0x-i2c` Industrial I/O (IIO) driver.
- **Controls and indicators.** `libgpiod` v2 finds the GPIO controller by its
  `pinctrl-rp1` label. Two KY-004 buttons provide ARM and MANUAL inputs with
  50 ms debounce. Three RGB LEDs indicate disarmed (blue), armed (green) and
  recording (red). The 1.3-inch SH1106 SPI OLED uses `/dev/spidev0.0` and
  two-column offset to display status on its 128×64 panel.
- **Recording and shutdown.** The main thread runs the state machine
  `DISARMED ↔ ARMED → RECORDING → ARMED`. Before starting capture worker
  (`pthread`), the daemon checks with `statvfs()` that at least 32 MiB is
  available. On `SIGTERM`, the worker finalizes shorter clip if it has
  recorded at least one frame.
- **Service and storage.** `systemd` starts `smartvisiond.service` at boot with
  `User=smartvision`. The `99-smartvision.rules` udev rules grant device access
  to the `smartvision` group. On the host, `manage_recordings.sh` downloads
  completed recordings over SFTP to timestamped directory under
  `captures-local/` and verifies SHA-256 checksums before offering to remove
  the originals.
- **Boot media.** `buildroot_wifi_ssh_start.sh` builds the microSD image.
  `buildroot_usb.sh` builds a USB image that selects its ext4 root partition
  by `PARTUUID`.

## Repository layout

```text
.
├── br2-external/
│   ├── board/smartvision/                # Firmware configuration, overlays and image hooks
│   ├── configs/smartvision_rpi5_defconfig
│   ├── package/smartvisiond/             # Buildroot package, systemd unit and udev rules
│   │   └── src/                          # C11 daemon, Makefile and license
│   ├── Config.in
│   ├── external.desc
│   └── external.mk
├── configs/
│   ├── ssh/ssh.conf.example
│   └── wifi/wpa_supplicant-wlan0.conf.example
├── docs/
├── buildroot_wifi_ssh_start.sh
├── buildroot_usb.sh
└── manage_recordings.sh
```

## Quick start

1. On Arch Linux x86_64 host, install the prerequisites and open the repository root. See the [build instructions](docs/Buildroot_build_instructions.md).
2. Copy `configs/ssh/ssh.conf.example` to `configs/ssh/ssh.conf`. Set `SMARTVISION_SSH_PUBKEY` to the path of your SSH **public** key.
3. Copy `configs/wifi/wpa_supplicant-wlan0.conf.example` to `configs/wifi/wpa_supplicant-wlan0.conf`. Set `country`, `ssid` and `psk`. The image includes these Wi-Fi credentials.
4. Run `./buildroot_wifi_ssh_start.sh` for microSD or `./buildroot_usb.sh` for USB.
5. Find `sdcard.img` or `smartvision-usb.img` in `~/.local/state/smartvision-rpi5/buildroot-smartvision-rpi5/images/`. Follow the build guide to flash the image and test the first recording.

## Documentation

- [Build instructions](docs/Buildroot_build_instructions.md) - host setup, image builds, SSH access, on-device tests and recording transfers.
- [System design](docs/DESIGN.md) - camera pipeline, trigger logic, service permissions, measured results and limitations.
- [Wiring](docs/wiring.md) - peripheral connections, physical header pins and Linux device interfaces.

## License

The `smartvisiond` daemon is distributed under the [MIT License](br2-external/package/smartvisiond/src/LICENSE).

```text
        .--.       _______________________________
       |O_o |    /                                 \
       |:_/ |   |  Big Brother is watching...       |
      //   \ \  <  [FSM: ARMED | PIR+ToF < 400 mm]  |
     (|     | )  \_________________________________/
    /'\_   _/`\
    \___)=(___/
```
