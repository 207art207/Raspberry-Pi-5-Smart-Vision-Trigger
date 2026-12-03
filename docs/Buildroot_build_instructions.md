# Building the Smart Vision Trigger image with Buildroot

This guide builds microSD or USB boot image for the Raspberry Pi 5 (1 GB, BCM2712 + RP1) on an EndeavourOS x86_64 host. The image includes the project's Wi-Fi configuration, OpenSSH and `/usr/bin/smartvisiond`. After boot, connect over SSH to test the peripherals and camera, then run the daemon to record JPEG images and Motion JPEG clips from manual or motion-triggered events.

| Component | Configuration |
|---|---|
| Buildroot | `2026.08.2` |
| External tree | `br2-external/`, registered as `SMARTVISION` |
| Board configuration | `smartvision_rpi5_defconfig` |
| Toolchain | Bootlin AArch64 glibc `2025.08-1`, GCC `15.1.0`, Linux headers `5.15.189` |
| Target kernel | Raspberry Pi Linux `6.12.61`, `bcm2712_defconfig`, 4 KiB pages |
| Userspace | `systemd`, OpenSSH, hostname `smartvision` |
| Peripheral support | IMX219 on CAM/DISP1, VL53L0X on I²C1, SPI0, GPIO through `libgpiod` v2 |

## 1. Prepare the build host

Use a checkout in a path without spaces. The first build requires internet access to download Buildroot, the cross-toolchain and the package sources.

On Arch Linux, install the host tools. This command also performs a full system upgrade.

```bash
sudo pacman -Syu --needed base-devel git wget cpio rsync bc unzip \
    bzip2 xz tar perl python openssh util-linux
```

Run the remaining build commands as a regular user from the repository root, where `buildroot_wifi_ssh_start.sh` is located. Buildroot downloads the AArch64 cross-toolchain automatically.

## 2. Configure SSH and Wi-Fi

Create the local configuration files from the tracked examples. These commands preserve existing configurations when run again.

```bash
[ -e configs/ssh/ssh.conf ] ||
    install -m 0600 configs/ssh/ssh.conf.example configs/ssh/ssh.conf

[ -e configs/wifi/wpa_supplicant-wlan0.conf ] ||
    install -m 0600 configs/wifi/wpa_supplicant-wlan0.conf.example \
        configs/wifi/wpa_supplicant-wlan0.conf
```

### SSH key

Edit `configs/ssh/ssh.conf` and set `SMARTVISION_SSH_PUBKEY` to the path of your **public** key. For example:

```bash
SMARTVISION_SSH_PUBKEY="$HOME/.ssh/id_ed25519.pub"
```

If you need a new key pair and the filename is available, generate it on the host:

```bash
ssh-keygen -t ed25519 -f "$HOME/.ssh/id_ed25519"
```

The build script reads the public key path from `ssh.conf` and installs the public key as `/root/.ssh/authorized_keys` in the image. Keep the matching private key, `id_ed25519`, in `~/.ssh/` on the host.

### Wi-Fi network

Edit `configs/wifi/wpa_supplicant-wlan0.conf`. Set `country` to your two-letter country code, `ssid` to the network name and `psk` to the Wi-Fi password. The example uses `key_mgmt=WPA-PSK`.

**The resulting image contains the Wi-Fi credentials.** Use a demonstration network when building an image that will be shared.

## 3. Build the image

Run the build commands on the host from the repository root. Choose the subsection for your boot device. Both builds use the SSH and Wi-Fi configuration from section 2 and share the same Buildroot output directory.

```bash
OUT="$HOME/.local/state/smartvision-rpi5/buildroot-smartvision-rpi5"
```

### microSD card

For the first build, run:

```bash
./buildroot_wifi_ssh_start.sh
```

If you have changed the `smartvisiond` sources since the previous build, use the following command instead. `smartvisiond-dirclean` removes the cached build directory for this package so Buildroot copies and compiles the current sources.

```bash
make -C "$OUT" smartvisiond-dirclean && ./buildroot_wifi_ssh_start.sh
```

The resulting image is `$OUT/images/sdcard.img`.

### USB flash drive

For both the first build and subsequent builds, run:

```bash
./buildroot_usb.sh
```

The USB script runs `smartvisiond-dirclean` automatically when it finds an existing configured output directory. It then runs the standard build, copies `sdcard.img` and updates the copy for USB boot. It assigns new disk ID and sets `root=PARTUUID=…-02` in the boot partition's `cmdline.txt` so the kernel can find the ext4 root partition.

After verifying the disk ID and reading back `cmdline.txt`, the script prints `USB image ready` and the path to `$OUT/images/smartvision-usb.img`. Use this script each time you want fresh USB image.

### Build configuration

The standard build checks the local SSH and Wi-Fi inputs, verifies the Buildroot `2026.08.2` tag and applies `smartvision_rpi5_defconfig`. It checks that `BR2_PACKAGE_SMARTVISIOND=y` is enabled. The post-build hook checks that `/usr/bin/smartvisiond` is executable before packaging the root filesystem.

Both scripts accept `SMARTVISION_WPA_CONF`. For example, to build USB image with a different Wi-Fi configuration:

```bash
SMARTVISION_WPA_CONF="$HOME/.config/smartvision/wlan0.conf" ./buildroot_usb.sh
```

After changing the Wi-Fi configuration or SSH public key, rerun the script for your boot device. It passes the provisioning inputs to the post-build hook. Full `make -C "$OUT"` without those inputs causes the hook to remove the corresponding configuration from the target filesystem.

## 4. Locate and verify the image

| Output | Contents |
|---|---|
| `$OUT/images/sdcard.img` | Complete 641 MiB microSD image |
| `$OUT/images/smartvision-usb.img` | Complete 641 MiB USB image produced by `buildroot_usb.sh` |
| `$OUT/images/boot.vfat` | 128 MiB FAT32 boot partition used to assemble the microSD image |
| `$OUT/images/rootfs.ext4` | 512 MiB ext4 root filesystem |
| `$OUT/images/Image` | AArch64 Linux kernel |
| `$OUT/build.log` | Output from the main Buildroot `make` invocation |

During packaging, `post-image.sh` checks that the VL53L0X overlay applies to all three Pi 5 base device trees. It reads the firmware configuration and both camera and sensor overlays back from `sdcard.img`. Successful check prints `Verified firmware configuration and both overlays in sdcard.img`.

## 5. Write the image and connect over SSH

1. Open Raspberry Pi Imager, select **Raspberry Pi 5** and choose **Use custom**.
2. For a microSD card, open `sdcard.img`. For a USB flash drive, open `smartvision-usb.img`.
3. Select the destination device. **Writing the image erases that device.** Check its model and capacity before continuing.
4. Skip OS customisation if prompted. The image already contains the Wi-Fi configuration and SSH public key. Wait for Imager to finish writing and verifying.
5. With the Pi powered off, connect the IMX219 to **CAM/DISP1** and connect the peripherals as shown in the [wiring guide](wiring.md).
6. Insert the microSD card or plug the flash drive into a USB-A port, then power on the Pi. For the USB boot test, leave the microSD slot empty. The Pi's bootloader must include USB mass storage (`4`) in its `BOOT_ORDER`.

Find `smartvision` in the router's DHCP client list. On the **host**, run the following commands from the repository root. If your private key has different path from the public key with `.pub` removed, set `PI_KEY` to that private key explicitly.

```bash
source ./configs/ssh/ssh.conf
PI_KEY="${SMARTVISION_SSH_PUBKEY%.pub}"
printf 'Raspberry Pi IPv4 address: '
IFS= read -r PI_IP
PI="root@$PI_IP"
ssh_opts=(-o IdentitiesOnly=yes -o PreferredAuthentications=publickey -i "$PI_KEY")

ssh -t "${ssh_opts[@]}" "$PI"
```

Run the following checks **on the Pi**:

```sh
hostname
cat /proc/1/comm
uname -r
ip -4 addr show dev wlan0
systemctl is-active wpa_supplicant@wlan0.service systemd-networkd.service sshd.service
command -v smartvisiond
smartvisiond --help
```

Expect hostname `smartvision`, `systemd` as PID 1, a `6.12.61` kernel, an IPv4 address on `wlan0` and three `active` services. The daemon should resolve to `/usr/bin/smartvisiond`. Its help output lists `--output-dir`, `--selftest` and `--capture-test`.

For USB build, also verify which device actually supplies the mounted root filesystem:

```sh
cat /proc/cmdline
root_device=$(awk '$5 == "/" {print $3; exit}' /proc/self/mountinfo)
readlink -f "/sys/dev/block/$root_device"
df -h /var/lib /tmp
```

The command line should contain the USB image's `root=PARTUUID=…-02`. The sysfs path should pass through USB controller and end in the drive's second partition, for example `block/sda/sda2`. `/var/lib` uses the persistent root filesystem. `/tmp` uses RAM and loses its contents on reboot.

## 6. Check peripheral detection

With the IMX219 and VL53L0X connected, run the following commands on the Pi:

```sh
gpiodetect
ls -l /dev/spidev0.0
cat /sys/bus/iio/devices/iio:device*/name
v4l2-ctl --list-devices
```

| Interface | Expected result |
|---|---|
| GPIO | `gpiodetect` lists a controller with the label `pinctrl-rp1`. |
| SPI | `/dev/spidev0.0` exists for SPI0 chip select 0. |
| Industrial I/O (IIO) | One of the device names is `vl53l0x`. |
| Video4Linux2 (V4L2) | The device list includes `rp1-cfe`. Inspect its media graph with `media-ctl -d /dev/mediaN -p`, replacing `N` with the number listed for that controller. |

GPIO chip, IIO device and media device numbers can change between boots. Identify devices by their label, name or driver.

## Troubleshoot first-boot networking

If the Pi doesnʼt appear on Wi-Fi, connect through Ethernet using DHCP or use the dedicated debug UART (`ttyAMA10`, 115200 8N1). On the Pi inspect the current boot log:

```sh
journalctl -b -u wpa_supplicant@wlan0.service -u systemd-networkd.service
```

The `wpa_supplicant` entries show whether `wlan0` associated with the access point. The `systemd-networkd` entries show whether the interface obtained a DHCP lease.

## 7. Test the peripherals and camera

Run these tests on the Pi using the `smartvisiond` binary installed in the image.

### Sensors, buttons, LEDs and OLED

```sh
smartvisiond --selftest
```

The self-test runs for 15 seconds. The blue (`DISARMED`), green (`ARMED`) and red (`RECORDING`) LEDs light up in sequence for five seconds each. These transitions are timed by the self-test.

Check that all four sides of the OLED border are visible. Move an object toward and away from the VL53L0X, press each button and move in front of the PIR sensor. The displayed distance and input states should respond. At the end, the terminal reports valid and out-of-range distance readings, read errors and GPIO activations.

### IMX219 still image and video

```sh
smartvisiond --capture-test /tmp
ls -lh /tmp/test.jpg /tmp/test.avi
```

Move an object across the camera's field of view during capture. A successful run saves the first recorded frame as `/tmp/test.jpg` and an approximately three-second Motion JPEG clip as `/tmp/test.avi`, both at 640×480. The terminal reports the frame count, elapsed time, measured frame rate and file sizes.

Both outputs use a 180-degree rotation by default. To check the sensor's original orientation, run `smartvisiond --capture-test /tmp --no-rotate`. Each successful run replaces the previous `test.jpg` and `test.avi` in that directory.

## 8. Test the recording daemon

Run the daemon in the foreground on the Pi:

```sh
df -h /var/lib
smartvisiond --output-dir /var/lib/smartvision
```

The daemon creates the output directory if needed. `/var/lib/smartvision` is also the default when you run `smartvisiond` without arguments. Recordings there survive reboot. For temporary recordings, use `smartvisiond --output-dir /tmp/sv-out`. The recorder requires at least 32 MiB of available space to start an event. If space falls below that threshold, the OLED shows `DISK LOW` when trigger occurs.

| Test | Action | Expected result |
|---|---|---|
| Arm and disarm | Start the daemon. Press ARM to arm it, press again to disarm, then arm it once more. | The initial state is `DISARMED` with a blue LED. `ARMED` lights the green LED. |
| Manual recording | While armed, press MANUAL. | The red LED lights during recording. After `capture saved`, the daemon returns to `ARMED`. The OLED shows `Last: MANUAL` and the event count increases by one. |
| PIR and distance trigger | Wait for `PIR: LOW`, then trigger motion and hold an object 20–30 cm from the VL53L0X. | A PIR rising edge opens a one-second window. Two valid readings below 400 mm within that window start one recording with `reason=PIR+TOF`. A continuously high PIR input produces no further automatic recording until it returns low and rises again. |
| Stop during recording | While armed, press MANUAL. About one second after `state=RECORDING`, press **Ctrl+C** while the red LED is still on. | If at least one frame has been recorded, the terminal prints `capture saved` with `(interrupted)`. The daemon finalizes a shorter AVI, turns off the indicators and exits. |

Immediately after the daemon exits, check its exit status and output files:

```sh
echo "$?"
ls -lh /var/lib/smartvision
```

Expect exit status `0` after a clean shutdown. Each saved event produces `event_YYYYMMDD_HHMMSS_<seq>.jpg` and a matching `.avi`. Use the names in the current run's `capture saved` messages to identify its files in a directory that already contains recordings. Pressing **Ctrl+C** in `ARMED` or `DISARMED` verifies idle shutdown. To verify a shortened AVI, interrupt an active recording after its first frame.

## 9. Download and verify the recordings

Leave the SSH session with `exit`. Run the following commands **on the host**, from the repository root in the same terminal used in section 5. `scp` uses the SFTP server included in the image.

```bash
mkdir -p captures-local
DEST=$(mktemp -d captures-local/pi5-test-XXXXXX)
scp -r "${ssh_opts[@]}" "$PI:/var/lib/smartvision" "$DEST/"
```

If you also ran the camera test in section 7, copy its files before rebooting the Pi:

```bash
scp "${ssh_opts[@]}" "$PI:/tmp/test.jpg" "$PI:/tmp/test.avi" "$DEST/"
```

Open JPEG to check colour and orientation. Play the matching AVI to check movement. If `ffprobe` is installed on the host, inspect the captured event files:

```bash
for avi in "$DEST"/smartvision/event_*.avi; do
    file "${avi%.avi}.jpg"
    ffprobe -v error -select_streams v:0 -count_frames \
        -show_entries format=filename:stream=codec_name,width,height,duration,nb_read_frames \
        -of compact "$avi"
done
```

Expect a 640×480 JPEG for each event and `codec_name=mjpeg`, `width=640`, `height=480` for its AVI. Full recordings last about three seconds. For the recording interrupted after about one second, check that the duration is shorter and `nb_read_frames` is at least one.
