# Smart Vision Trigger - Wiring Diagram (Raspberry Pi 5)

## Pinout Summary

| Module | Module Pin | Jumper Wire Color | Raspberry Pi Pin (Signal / BCM) | Physical J8 Pin (Raspberry Pi) | Notes |
| --- | --- | --- | --- | --- | --- |
| Power Rails (MB-102) | 3.3V (+ rail) | Red | 3V3 | Pin 1 | Main 3.3V rail on MB-102 breadboard |
| Power Rails (MB-102) | GND (- rail) | Black | GND | Pin 6 | Common ground on MB-102 breadboard |
| Power Rails (MB-102) | 5V (dedicated line) | Red | 5V | Pin 2 | Direct to HC-SR505 only |
| VL53L0X-V2 (ToF, I2C1 0x29) | VIN | Red | 3V3 (MB-102 rail) | Pin 1 | 3.3V power |
| VL53L0X-V2 (ToF, I2C1 0x29) | GND | Brown | GND (MB-102 rail) | Pin 6 | Common ground |
| VL53L0X-V2 (ToF, I2C1 0x29) | SDA | Yellow | GPIO2 (I2C1 SDA) | Pin 3 | I2C1 data |
| VL53L0X-V2 (ToF, I2C1 0x29) | SCL | Blue | GPIO3 (I2C1 SCL) | Pin 5 | I2C1 clock |
| VL53L0X-V2 (ToF, I2C1 0x29) | GPIO1 | - | Not connected | - | - |
| VL53L0X-V2 (ToF, I2C1 0x29) | XSHUT | - | Not connected | - | - |
| OLED SH1106 1.3" 7-pin (SPI0/CE0) | GND | Black | GND (MB-102 rail) | Pin 6 | Common ground |
| OLED SH1106 1.3" 7-pin (SPI0/CE0) | VCC | Red | 3V3 (MB-102 rail) | Pin 1 | 3.3V power |
| OLED SH1106 1.3" 7-pin (SPI0/CE0) | CLK | Purple | GPIO11 (SPI0 SCLK) | Pin 23 | SPI0 clock |
| OLED SH1106 1.3" 7-pin (SPI0/CE0) | MOSI (D1 / SDA) | Orange | GPIO10 (SPI0 MOSI) | Pin 19 | SPI0 data (write-only display) |
| OLED SH1106 1.3" 7-pin (SPI0/CE0) | RES | Green | GPIO24 | Pin 18 | Reset via `libgpiod` v2 |
| OLED SH1106 1.3" 7-pin (SPI0/CE0) | DC | Blue | GPIO25 | Pin 22 | Data/Command via `libgpiod` v2 |
| OLED SH1106 1.3" 7-pin (SPI0/CE0) | CS | Yellow | GPIO8 (SPI0 CE0) | Pin 24 | Managed by `spi0` controller |
| HC-SR505 (PIR motion sensor) | VCC (+) | Red | 5V | Pin 2 | 5V power directly from Pin 2 |
| HC-SR505 (PIR motion sensor) | OUT | Purple | GPIO17 | Pin 11 | ~3.3V HIGH output |
| HC-SR505 (PIR motion sensor) | GND (-) | Brown | GND (MB-102 rail) | Pin 6 | Common ground |
| KY-004 #1 (ARM / DISARM) | S (Signal) | White | GPIO5 | Pin 29 | Active-LOW, press pulls to GND |
| KY-004 #1 (ARM / DISARM) | VCC (+) | Orange | 3V3 (MB-102 rail) | Pin 1 | On-board 3.3V pull-up |
| KY-004 #1 (ARM / DISARM) | GND (-) | Brown | GND (MB-102 rail) | Pin 6 | Common ground |
| KY-004 #2 (Manual trigger) | S (Signal) | Gray | GPIO6 | Pin 31 | Active-LOW, manual trigger in ARMED state |
| KY-004 #2 (Manual trigger) | VCC (+) | Orange | 3V3 (MB-102 rail) | Pin 1 | On-board 3.3V pull-up |
| KY-004 #2 (Manual trigger) | GND (-) | Brown | GND (MB-102 rail) | Pin 6 | Common ground |
| RGB LED #1 (Red = RECORDING) | R (red anode) | Red | GPIO23 | Pin 16 | Via ~220 Ohm resistor |
| RGB LED #1 (Red = RECORDING) | Cathode (-) (longest leg) | Black | GND (MB-102 rail) | Pin 6 | Common cathode to GND |
| RGB LED #1 (Red = RECORDING) | G / B (unused) | - | Not connected | - | - |
| RGB LED #2 (Green = ARMED) | G (green anode) | Green | GPIO22 | Pin 15 | Via ~220 Ohm resistor |
| RGB LED #2 (Green = ARMED) | Cathode (-) (longest leg) | Black | GND (MB-102 rail) | Pin 6 | Common cathode to GND |
| RGB LED #2 (Green = ARMED) | R / B (unused) | - | Not connected | - | - |
| RGB LED #3 (Blue = DISARMED) | B (blue anode) | Blue | GPIO27 | Pin 13 | Via ~220 Ohm resistor |
| RGB LED #3 (Blue = DISARMED) | Cathode (-) (longest leg) | Black | GND (MB-102 rail) | Pin 6 | Common cathode to GND |
| RGB LED #3 (Blue = DISARMED) | R / G (unused) | - | Not connected | - | - |
| PL2303 USB-to-UART (3.3V TTL) | RX (adapter) | Yellow | UART10 TX (`ttyAMA10`) | 3-pin Debug UART | Cross-connected TX -> RX |
| PL2303 USB-to-UART (3.3V TTL) | TX (adapter) | Blue | UART10 RX (`ttyAMA10`) | 3-pin Debug UART | Cross-connected RX <- TX |
| PL2303 USB-to-UART (3.3V TTL) | GND | Black | UART10 GND | 3-pin Debug UART | Common ground |
| PL2303 USB-to-UART (3.3V TTL) | VCC (adapter) | Red (unconnected) | Not connected | - | Pi 5 powered via USB-C only |
| IMX219 8MP CSI Camera | CSI-2 ribbon (22-pin) | - | CAM/DISP 1 | CAM/DISP 1 port | - |

## Bus and Linux Driver Reference

| Device | Interface / Bus | Linux Driver / Device Node |
| --- | --- | --- |
| IMX219 (8MP CSI) | CSI-2 (`CAM/DISP 1`) | `imx219` + `rp1-cfe` (`/dev/media*`, `/dev/video*` via `rp1-cfe-csi2_ch0`) |
| VL53L0X-V2 | I2C1 (`0x29`, GPIO2/3) | `vl53l0x-i2c` (`/sys/bus/iio/devices/iio:device*`) |
| OLED SH1106 1.3" | SPI0 CE0 (GPIO8/10/11) + GPIO24/25 | `spidev` (`/dev/spidev0.0`) + `libgpiod` v2 (`pinctrl-rp1`) |
| HC-SR505 (PIR) | GPIO17 | `libgpiod` v2 (`pinctrl-rp1`) |
| KY-004 ×2 | GPIO5, GPIO6 | `libgpiod` v2 (`pinctrl-rp1`) |
| 3× RGB LED | GPIO22, GPIO23, GPIO27 | `libgpiod` v2 (`pinctrl-rp1`) |
| PL2303 UART | UART10 (3-pin Debug UART) | `amba-pl011` (`/dev/ttyAMA10`, 115200 8N1) |
