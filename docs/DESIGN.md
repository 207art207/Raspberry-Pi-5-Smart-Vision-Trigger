# Smart Vision Trigger design

## 1. System overview and hardware architecture

Smart Vision Trigger runs on a Raspberry Pi 5 with 1 GB of RAM, a BCM2712 processor and an RP1 I/O controller. The system starts disarmed. Once armed, it records on  button press or when motion and distance confirm the same event. Each successful event produces one JPEG photograph and one Motion JPEG AVI clip in `/var/lib/smartvision`. The LEDs show the current state. The OLED also shows the sensor readings, event count and last trigger.

| Device | Bus or connection | Kernel driver or interface | Device node or attribute |
|---|---|---|---|
| IMX219 camera | CSI-2, CAM/DISP 1 | `imx219`, `rp1-cfe`, V4L2 Media Controller | `/dev/media*`, `/dev/v4l-subdev*`, `/dev/video*`, discovered at runtime |
| VL53L0X distance sensor | I²C1, address `0x29`, SDA GPIO2, SCL GPIO3 | `vl53l0x-i2c`, Industrial I/O (IIO) | `in_distance_raw` and `in_distance_scale` under `/sys/bus/iio/devices/iio:device*` |
| HC-SR505 motion sensor | GPIO17 | RP1 GPIO character device via `libgpiod` v2 | `/dev/gpiochip*` with label `pinctrl-rp1` |
| Two KY-004 buttons | GPIO5 ARM, GPIO6 MANUAL | RP1 GPIO, active-low, 50 ms debounce | Same RP1 GPIO chip |
| Three RGB LEDs | GPIO27 blue, GPIO22 green, GPIO23 red | RP1 GPIO outputs | Same RP1 GPIO chip |
| SH1106 OLED | SPI0, SCLK GPIO11, MOSI GPIO10, CE0 GPIO8 | `spidev`, RP1 GPIO for DC and reset | `/dev/spidev0.0`, DC GPIO25, RES GPIO24 |
| PL2303 debug adapter | Dedicated three-pin debug UART | `amba-pl011` on the Pi | `/dev/ttyAMA10`, 115200 8N1 |

The daemon finds the GPIO chip by label and requests the offsets in the table. Each active LED anode has 220 Ω series resistor. The OLED uses SPI mode 0 at 1 MHz. The SPI controller drives CE0. The display driver adds two columns to each page address to align the visible 128×64 area with the SH1106's 132×64 RAM. See the [wiring table](wiring.md) for physical header pins and power connections.

## 2. Embedded Linux image and Device Tree

The host scripts build Buildroot `2026.08.2` with `smartvision_rpi5_defconfig`. `BR2_EXTERNAL` points to `br2-external/`, whose registered name is `SMARTVISION`. The external tree contains the board configuration, image hooks and local `smartvisiond` package. The Bootlin AArch64 glibc `2025.08-1` toolchain provides GCC `15.1.0` and Linux `5.15.189` userspace headers. The target runs Raspberry Pi Linux `6.12.61` with `bcm2712_defconfig`, the Buildroot 4 KiB page-size fragment and the project's `linux-fragment.config`.

The firmware enables I²C and SPI and loads `imx219` and `smartvision-vl53l0x`. The following fragment from the sensor overlay enables the header I²C bus and describes the VL53L0X address and supply. The `compatible` string lets the kernel bind the `vl53l0x-i2c` module.

```dts
fragment@0 {
	target = <&i2c_arm>;
	__overlay__ {
		#address-cells = <1>;
		#size-cells = <0>;
		status = "okay";

		proximity@29 {
			compatible = "st,vl53l0x";
			reg = <0x29>;
			vdd-supply = <&vdd_3v3_reg>;
		};
	};
};
```

`post-image.sh` compiles the overlay, checks it against all three packaged Pi 5 base Device Trees and reads the firmware configuration and overlays back from the finished boot partition. Both images use MBR partition table with 128 MiB FAT32 boot partition and 512 MiB ext4 root partition. The microSD image uses `root=/dev/mmcblk0p2`. `buildroot_usb.sh` assigns the USB image new disk ID and writes `root=PARTUUID=<disk-id>-02`, so USB boot is independent of the `/dev/sdX` name assigned by Linux.

## 3. V4L2 media pipeline and capture architecture

`camera_v4l2.c` opens the Media Controller whose driver is `rp1-cfe` and resolves its entities to device nodes. On the tested board, IMX219 pad 0 connects to `csi2` pad 0 through an enabled, immutable link. The daemon enables the link from `csi2` pad 4 to `rp1-cfe-csi2_ch0` pad 0. It checks `SRGGB8_1X8` on the sensor and CSI-2 pads and requests `V4L2_PIX_FMT_SRGGB8` (`RGGB`) on capture. The tested 640×480 mode returned 640 bytes per line and 307,200 bytes per frame.

The daemon sets `VBLANK=3046` first because vertical blanking changes the sensor's exposure limit. It then sets `EXPOSURE=3000`, `ANALOGUE_GAIN=200` and `DIGITAL_GAIN=512`.

1. Request four V4L2 MMAP buffers, map them with `mmap()`, queue them and start streaming. The Camera Front End (CFE) uses direct memory access (DMA) to fill driver-managed buffers.
2. Wait with `poll()`, dequeue a completed buffer and validate its contents. Discard four warm-up frames. For each retained frame, use the negotiated stride to read the Bayer samples and reconstruct RGB by bilinear interpolation.
3. Subtract `BLACK_LEVEL_RAW8 = 16`, clamp at zero and apply fixed red, green and blue gains of `341/256`, `273/256` and `376/256`. A 256-entry lookup table applies gamma `1/2.2`. The default 180° rotation is applied when writing RGB pixels. `--no-rotate` preserves sensor orientation.
4. Return the raw buffer to the driver before JPEG compression. `libjpeg-turbo` encodes the RGB frame at quality 80 using `jpeg_mem_dest()`. The first encoded frame becomes both the photograph and the first video frame.

The three-second recording interval starts with the first retained frame. The project's RIFF/AVI 1.0 muxer writes each JPEG as `00dc` chunk in `movi`. On close, it writes the `idx1` index and updates the sizes, frame count and playback rate from measured elapsed time.

## 4. Event loop, concurrency and state transitions

`vision_daemon_run()` keeps the finite-state machine (FSM), GPIO inputs and display in the main thread. Its `poll()` waits on three file descriptors. The timeout schedules IIO distance reads, normally every 250 ms and every 100 ms during motion confirmation.

```mermaid
flowchart LR
    GPIO["Button and PIR edges"] --> G["hw_gpio_fd()"]
    SIG["SIGINT or SIGTERM"] --> S["signalfd"]
    G --> P["poll()"]
    S --> P
    E["eventfd"] --> P
    P --> M["Main thread and FSM"]
    T["Timed IIO reading"] --> M
    M --> O["LEDs, OLED and journal"]
    M --> W["Capture worker"]
    W --> F["JPEG and AVI"]
    W --> E
```

```mermaid
stateDiagram-v2
    [*] --> DISARMED
    DISARMED --> ARMED : ARM button
    ARMED --> DISARMED : ARM button
    ARMED --> RECORDING : MANUAL or confirmed PIR and ToF
    RECORDING --> ARMED : Worker finishes
```

PIR rising edge while armed opens a 1,000 ms window measured from the monotonic edge timestamp. Two valid time-of-flight (ToF) readings below 400 mm confirm the event. The conversion is `raw × scale × 1000` in millimetres. Raw values at or below zero and at or above 8190 are rejected. `pir_latched` requires the PIR signal to return low before another rising edge can open window. MANUAL triggers immediately while armed. Additional triggers during recording are ignored.

Before starting the `pthread` worker, `recorder_start()` checks for at least 32 MiB available to the service user with `statvfs()`. If space is low, the display shows `DISK LOW` and the system stays armed. An exclusive `.pending` file reserves the name `event_YYYYMMDD_HHMMSS_<seq>`. The worker calls `camera_record_event()` and signals completion through `eventfd`. The main thread joins the worker before reading its result.

On shutdown, the main thread sends `SIGUSR1` to an active worker. Its handler sets a thread-local stop flag. With at least one recorded frame, the worker can finalize  shorter AVI. If stopped before the first frame, it cancels the event.

## 5. Service management and least privilege

`systemd` runs as PID 1. The package creates the `smartvision` system user and group through `SMARTVISIOND_USERS`. The preset enables `smartvisiond.service` for `multi-user.target`. The service starts `/usr/bin/smartvisiond --output-dir /var/lib/smartvision` with `User=smartvision` and `Group=smartvision`. `StateDirectory=smartvision` provides a writable directory with mode `0750`. Recordings have mode `0600`.

`99-smartvision.rules` grants group `smartvision` mode `0660` on matching GPIO, media, video and V4L2 subdevice nodes and on `spidev0.0`. The unit uses `NoNewPrivileges=yes`, `ProtectSystem=strict`, `ProtectHome=yes` and `PrivateTmp=yes`. `Restart=on-failure` retries after three seconds. `TimeoutStopSec=15` allows an active recording to finish during service shutdown. State transitions, trigger reasons and recording results appear in the system journal.

SSH access requires public key (PermitRootLogin prohibit-password), while passwordless root login on the local debug UART (ttyAMA10) remains enabled for bench diagnostics and would be disabled in a production image.

## 6. Verified measurements, limitations and future work

| Test on Raspberry Pi 5 | Observed result |
|---|---|
| Standalone capture | 74 frames in 3.028 s, 24.44 FPS. The saved AVI reports MJPEG, 640×480 and 74 frames. |
| Full service recordings | MANUAL produced 73 frames in 3.016 s. PIR+TOF produced 74 frames in 3.040 s. Both returned to `ARMED`. |
| Stop during recording | `SIGTERM` produced a shorter clip with 29 frames in 1.195 s. systemd reported `Result=success` and `ExecMainStatus=0`. |
| Boot and storage | The service started in `DISARMED` with `NRestarts=0` on the observed boot. A USB-root test reported 330.7 MiB available before further recordings. |

The camera path supports the verified RAW8 mode. Fixed exposure, gain and white balance make image quality depend on lighting. Adaptive exposure and white balance would be the first image-quality improvements. The current path bypasses the image signal processor's automatic exposure, white balance and focus controls (3A).

Recordings share the writable root filesystem. The 32 MiB check measures available space at trigger time. It reserves no blocks. Each completed file is renamed individually, so sudden power loss can leave an incomplete pair. Future storage layout could use GPT, `systemd-repart`, a dedicated writable data partition and a read-only root filesystem.

The host utility `manage_recordings.sh` transfers completed files over SFTP and verifies their SHA-256 checksums before offering to remove the originals. HTTPS upload and over-the-air (OTA) updates remain future work. See the [build and test instructions](Buildroot_build_instructions.md) for deployment, service checks and recording management.
