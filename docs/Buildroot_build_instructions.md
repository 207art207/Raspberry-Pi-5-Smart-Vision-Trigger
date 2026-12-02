# Building the Smart Vision Trigger image with Buildroot

This guide builds a bootable microSD image for the Raspberry Pi 5 (1 GB, BCM2712 + RP1) on an EndeavourOS x86_64 host. On first boot, the Pi connects to the configured Wi-Fi network, obtains an IPv4 address through DHCP and accepts SSH connections as `root` using your key.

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

```bash
./buildroot_wifi_ssh_start.sh
```

The script checks both input files, clones Buildroot on the first run, verifies the `2026.08.2` tag and applies `smartvision_rpi5_defconfig`. It checks the generated `.config` for the required toolchain, GPIO and Wi-Fi options before starting the build.

The build script checks that `BR2_PACKAGE_SMARTVISIOND=y` is present in the
generated `.config`. Before packaging the root filesystem, the post-build
hook checks that `/usr/bin/smartvisiond` is executable.

If your existing Buildroot output directory contains an earlier build of
`smartvisiond`, clear the package's cached build directory before rebuilding
the image. Run these commands from the repository root on the host.

```bash
OUT="$HOME/.local/state/smartvision-rpi5/buildroot-smartvision-rpi5"
make -C "$OUT" smartvisiond-dirclean && ./buildroot_wifi_ssh_start.sh
```

To use a Wi-Fi configuration stored elsewhere, pass its path for this build:

```bash
SMARTVISION_WPA_CONF="$HOME/.config/smartvision/wlan0.conf" \
    ./buildroot_wifi_ssh_start.sh
```

After changing the public key or Wi-Fi settings, rerun `./buildroot_wifi_ssh_start.sh`. The script passes both paths to `post-build.sh`. Running `make` directly without those variables causes the hook to remove the corresponding configuration from the target filesystem.

## 4. Locate and verify the image

```bash
OUT="$HOME/.local/state/smartvision-rpi5/buildroot-smartvision-rpi5"

ls -lh "$OUT/images/"{Image,boot.vfat,rootfs.ext4,sdcard.img}
sfdisk -l "$OUT/images/sdcard.img"
```

| Output | Contents |
|---|---|
| `$OUT/images/sdcard.img` | Complete 641 MiB disk image to write to the microSD card |
| `$OUT/images/boot.vfat` | 128 MiB FAT32 boot partition, starting at sector 2048 |
| `$OUT/images/rootfs.ext4` | 512 MiB ext4 root filesystem |
| `$OUT/images/Image` | AArch64 Linux kernel |
| `$OUT/build.log` | Output from the main `make` invocation |

During packaging, `post-image.sh` compiles the VL53L0X Device Tree overlay and checks that it applies to all three Raspberry Pi 5 base device trees included in the image. It then reads `config.txt`, `cmdline.txt`, `imx219.dtbo` and `smartvision-vl53l0x.dtbo` back from the boot partition inside `sdcard.img` and compares them with the input files.

A successful check prints:

```text
Verified firmware configuration and both overlays in sdcard.img
```

## 5. Write the microSD card and connect over SSH

1. Open Raspberry Pi Imager and select **Raspberry Pi 5**.
2. Select **Use custom** and open `sdcard.img` from the build output directory.
3. Select the microSD card. **Writing the image erases the selected device.** Check its model and capacity before continuing.
4. Skip OS customisation if prompted. The image already contains the Wi-Fi configuration and SSH public key.
5. Wait for writing and verification to finish. Insert the card into the powered-off Pi, then power it on.

Find `smartvision` in the router’s DHCP client list. On the **host**, replace the example IP address with the address assigned to the Pi. Pass the matching **private** key to `ssh -i`.

```bash
PI_IP=192.0.2.10  # Replace with the Pi's address.
ssh -o IdentitiesOnly=yes -i "$HOME/.ssh/id_ed25519" "root@$PI_IP"
```

After logging in, run the following commands **on the Pi**:

```sh
hostname
cat /proc/1/comm
uname -r
ip -4 addr show dev wlan0
systemctl is-active wpa_supplicant@wlan0.service systemd-networkd.service sshd.service
```

Expect hostname `smartvision`, `systemd` as PID 1, kernel release `6.12.61` with its build suffix and an IPv4 address on `wlan0`. The final command should print `active` three times.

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

Run both tests on the Raspberry Pi. The commands below use the binary installed
in the image. If you copied development build to `/tmp/smartvisiond`, use
that path for both commands.

### Sensors, buttons, LEDs and OLED

```sh
/usr/bin/smartvisiond --selftest
```

The test runs for 15 seconds. The blue (`DISARMED`), green (`ARMED`) and red
(`RECORDING`) LEDs light up in sequence for five seconds each. The OLED shows
the corresponding state.

Move an object toward and away from the VL53L0X, press each button and move
in front of the PIR sensor. Check that all four sides of the OLED border are
visible and that the displayed distance and input states respond. At the end
the terminal reports valid and out-of-range distance readings, read errors
and GPIO activations.

### IMX219 still image and video

Connect the IMX219 to CAM/DISP1. Run the following command and move object
across the camera's field of view during capture.

```sh
/usr/bin/smartvisiond --capture-test /tmp
```

A completed run saves the first recorded frame as `/tmp/test.jpg` and an
approximately three-second Motion JPEG clip as `/tmp/test.avi`, both at
640×480. The terminal reports the frame count, elapsed time, measured frame
rate and file sizes. Each successful run replaces the previous test files.

Both outputs use a 180-degree rotation by default. To check the sensor's
original orientation, run `/usr/bin/smartvisiond --capture-test /tmp --no-rotate`.

```bash
mkdir -p captures-local
scp -o IdentitiesOnly=yes -i "$HOME/.ssh/id_ed25519" \
    "root@${PI_IP}:/tmp/test.jpg" "root@${PI_IP}:/tmp/test.avi" captures-local/
```

Open the JPEG to check orientation and colour. Play the AVI to verify that
it shows the movement. If `ffprobe` is available on the host, you can also
inspect the codec, dimensions, duration and frame count.

```bash
ffprobe -v error -select_streams v:0 \
    -show_entries stream=codec_name,width,height,duration,nb_frames \
    -of default=noprint_wrappers=1 captures-local/test.avi
```
