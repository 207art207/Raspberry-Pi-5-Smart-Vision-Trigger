# Building the Smart Vision Trigger image with Buildroot

This guide builds microSD or USB boot image for the Raspberry Pi 5 (1 GB, BCM2712 + RP1) on an EndeavourOS x86_64 host. The image includes Wi-Fi, OpenSSH and the `smartvisiond` system service. At boot, systemd starts the daemon as the dedicated `smartvision` user in the `DISARMED` state. Manual and motion-triggered events are saved as JPEG images and Motion JPEG AVI clips in `/var/lib/smartvision`. Connect over SSH as `root` to inspect the service, read its journal and run the hardware tests. On the host, use `manage_recordings.sh` to download and verify completed recordings or clear them from the Pi while the service is running.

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

If you already have configured build and have changed the `smartvisiond` sources or packaging files, rebuild the package before generating the image. This also applies to changes to `smartvisiond.mk`, the systemd unit, the preset and the udev rules. `smartvisiond-dirclean` removes the cached build directory for this package so Buildroot repeats its build and installation steps.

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

The standard build checks the local SSH and Wi-Fi inputs, verifies the Buildroot `2026.08.2` tag, applies `smartvision_rpi5_defconfig` and checks that `BR2_PACKAGE_SMARTVISIOND=y` is enabled. Before packaging, `post-build.sh` checks that `/usr/bin/smartvisiond` is executable and that `smartvisiond.service`, `50-smartvisiond.preset` and `99-smartvision.rules` are installed.

Buildroot creates the `smartvision` system account and applies the systemd presets while assembling the root filesystem. Check the finished `rootfs.ext4` or the running Pi for the account and the `multi-user.target.wants/smartvisiond.service` link. The intermediate `$OUT/target` directory shows the installed package files before these final steps.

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

## 7. Verify the system service and record events

### Check autostart and permissions

Run these commands on the Pi immediately after boot, before starting or restarting the service manually.

```sh
systemctl is-enabled smartvisiond.service
systemctl is-active smartvisiond.service
systemctl --no-pager -l status smartvisiond.service
systemctl --no-pager show -p NRestarts smartvisiond.service
journalctl -b -u smartvisiond.service --no-pager
```

Expect `enabled`, `active` and an initial `state=DISARMED` entry in the journal. The blue LED should be on. `NRestarts=0` means the service started without an automatic retry on this boot.

Check the account, the running process and the device permissions.

```sh
id smartvision

pid=$(systemctl show -p MainPID --value smartvisiond.service)
if [ "$pid" -gt 0 ]; then
    awk '/^(Uid|Gid):/' "/proc/$pid/status"
fi

ls -ld /var/lib/smartvision
ls -l /dev/gpiochip* /dev/spidev0.0 /dev/media[0-9]* \
      /dev/video[0-9]* /dev/v4l-subdev[0-9]*
df -h /var/lib/smartvision
```

The process UID and GID should match the values printed by `id smartvision`. Buildroot assigns these numbers when it creates the image. The GPIO, SPI and camera device nodes should be owned by `root:smartvision` with mode `0660`. The daemon reads VL53L0X measurements through IIO sysfs attributes.

While the service is running, `/var/lib/smartvision` should be owned by `smartvision:smartvision` with mode `0750`. Recordings in this directory survive reboot. The recorder requires at least 32 MiB of available space to start an event. If space falls below that threshold, a trigger displays `DISK LOW` on the OLED.

### Test the triggers and stop during recording

Open two SSH sessions to the Pi. Follow the journal in the first session.

```sh
journalctl -b -fu smartvisiond.service
```

| Test | Action | Expected result |
|---|---|---|
| Arm and disarm | Press ARM, press it again to disarm, then arm once more. | The journal shows `ARMED`, `DISARMED`, then `ARMED`. The LED changes between green and blue. |
| Manual recording | While armed, press MANUAL and let the recording finish. | The LED turns red. The journal shows `reason=MANUAL`, then `capture saved` and `state=ARMED`. The OLED shows `Last: MANUAL`. |
| PIR and distance trigger | Wait for `PIR: LOW`, trigger motion and hold an object 20–30 cm from the VL53L0X. | A PIR rising edge opens a one-second window. Two valid distance readings below 400 mm start one recording with `reason=PIR+TOF`. The next automatic recording requires the PIR input to return low and rise again. |
| Stop during recording | Press MANUAL again. About one second after the red LED turns on, run `systemctl stop smartvisiond.service` in the second session. | The journal shows `shutdown: signal=15`. If at least one frame was recorded, `capture saved` includes `(interrupted)` and the daemon finalizes a shorter AVI. |

`Ctrl+C` in the session running `journalctl -f` closes the log viewer. Use `systemctl stop` for the service shutdown test.

After stopping the service, run these commands on the Pi.

```sh
systemctl --no-pager show -p ActiveState -p Result -p ExecMainStatus smartvisiond.service
ls -lh /var/lib/smartvision/
```

Expect `ActiveState=inactive`, `Result=success` and `ExecMainStatus=0`. Each saved event produces a matching `event_YYYYMMDD_HHMMSS_<seq>.jpg` and `.avi`, both owned by `smartvision:smartvision` with mode `0600`. Match the filename to the `capture saved` entry when checking a directory that already contains recordings.

If you are continuing with the standalone tests below, leave the service stopped. Otherwise, restore normal operation.

```sh
systemctl start smartvisiond.service
systemctl is-active smartvisiond.service
```

## 8. Run the standalone peripheral and camera tests

These optional tests run in the SSH shell on the Pi. Stop the service first so the test process has exclusive access to the hardware.

```sh
systemctl stop smartvisiond.service
smartvisiond --selftest
```

The self-test runs for 15 seconds. The blue, green and red LEDs light up for five seconds each. Check that all four sides of the OLED border are visible. Move an object toward and away from the VL53L0X, press each button and move in front of the PIR sensor. At the end, the terminal reports valid and out-of-range distance readings, read errors and GPIO activations.

With the service still stopped, test the IMX219.

```sh
smartvisiond --capture-test /tmp
ls -lh /tmp/test.jpg /tmp/test.avi
```

Move an object across the camera's field of view during capture. Successful run saves the first frame as `/tmp/test.jpg` and an approximately three-second Motion JPEG clip as `/tmp/test.avi`, both at 640×480. Both outputs use a 180-degree rotation by default. To test the sensor's original orientation, run `smartvisiond --capture-test /tmp --no-rotate`. Each successful run replaces the previous `test.jpg` and `test.avi` in that directory.

Restart the service after testing. It starts in `DISARMED`.

```sh
systemctl start smartvisiond.service
systemctl is-active smartvisiond.service
```

## 9. Manage and verify recordings from the host

Run `manage_recordings.sh` on the **host** from the repository root. It connects to the Pi as `root` over SSH and downloads recordings through SFTP. You can leave `smartvisiond.service` running. The script skips events that still have a `.pending` reservation and works from the list of files collected for this run.

```bash
./manage_recordings.sh
```

Choose an action, then enter the Pi's IPv4 address or hostname. You can also pass the address as an argument. If you are using the host terminal from section 5, this command reuses its address and private key:

```bash
PI_KEY="$PI_KEY" ./manage_recordings.sh "$PI_IP"
```

By default, the script reads `SMARTVISION_SSH_PUBKEY` from `configs/ssh/ssh.conf` and derives the private key path by removing `.pub`. Set `PI_KEY` when your private key uses a different path.

| Menu option | What happens |
|---|---|
| `1) Transfer recordings to this host` | Downloads the selected `.jpg` and `.avi` files from `/var/lib/smartvision` and verifies their SHA-256 checksums. At the final prompt, press **Enter** to keep the originals on the Pi or type **`MOVE`** to remove the verified files from the Pi. |
| `2) Delete recordings from the Raspberry Pi without copying` | Lists the selected files. Type **`DELETE`** to remove them without creating a backup, or press **Enter** to cancel. |

Before deleting each file, the script checks its reservation, file type and checksum again. Recordings created after the list was collected stay on the Pi. If cleanup is interrupted, run the script again to see which files remain.

### Locate and verify a transfer

Each transfer uses the host's local date and time for the directory name, for example `captures-local/2026-12-04_18-42-07/`. The event files and `SHA256SUMS` are directly inside that directory. If a download or checksum check fails, the directory retains `SHA256SUMS.partial` and the script exits before offering to remove the originals.

For the first test, choose option `1` and press **Enter** after verification. To check the local copy later, enter the directory path printed by the script:

```bash
printf 'Verified transfer directory: '
IFS= read -r DEST
(cd -- "$DEST" && sha256sum --check --strict SHA256SUMS)
```

To verify that the media also decodes correctly, run the following on the host with `file`, `ffprobe` and `ffmpeg` installed:

```bash
(
    set -e
    cd -- "$DEST"

    while read -r _ name; do
        case "$name" in
            *.jpg) file "$name" ;;
            *.avi)
                ffprobe -v error -select_streams v:0 -count_frames \
                    -show_entries format=filename:stream=codec_name,width,height,duration,nb_read_frames \
                    -of compact "$name"
                ;;
        esac
        ffmpeg -nostdin -v error -xerror -i "$name" -map 0:v:0 -f null -
    done < SHA256SUMS
)
```

Expect a 640×480 JPEG and a 640×480 MJPEG AVI for each saved event. Full recordings last about three seconds. For the event interrupted by `systemctl stop`, compare `nb_read_frames` with the corresponding `capture saved` journal entry. The shorter AVI should decode through its final frame.

### Copy the standalone camera test

The `--capture-test /tmp` command from section 8 writes `/tmp/test.jpg` and `/tmp/test.avi`. To keep these files, copy them before rebooting the Pi. Run this in the **host terminal from section 5**, where `PI` and `ssh_opts` are defined:

```bash
mkdir -p captures-local
TEST_DEST=$(mktemp -d captures-local/camera-test-XXXXXX)
scp "${ssh_opts[@]}" "${PI}:/tmp/test.jpg" "${PI}:/tmp/test.avi" "$TEST_DEST/"
printf 'Camera test files saved in %s\n' "$TEST_DEST"
```
