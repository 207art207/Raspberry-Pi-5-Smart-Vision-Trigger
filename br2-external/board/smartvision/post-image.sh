#!/bin/sh
set -eu

board_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
firmware="$BINARIES_DIR/rpi-firmware"
overlay=smartvision-vl53l0x
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT

# Refresh editable text files even when the firmware package is already built
install -m 0644 "$board_dir/config.txt" "$firmware/config.txt"
install -m 0644 "$board_dir/cmdline.txt" "$firmware/cmdline.txt"
"$HOST_DIR/bin/dtc" -@ -I dts -O dtb -o "$firmware/overlays/$overlay.dtbo" \
	"$board_dir/overlays/$overlay.dts"

for board in bcm2712-rpi-5-b bcm2712d0-rpi-5-b bcm2712-d-rpi-5-b; do
	"$HOST_DIR/bin/fdtoverlay" -i "$BINARIES_DIR/$board.dtb" \
		-o "$scratch/merged.dtb" "$firmware/overlays/$overlay.dtbo"
done

support/scripts/genimage.sh -c "$board_dir/genimage.cfg"

# The FAT partition begins at byte 1048576, as specified in genimage.cfg
for file in config.txt cmdline.txt overlays/imx219.dtbo "overlays/$overlay.dtbo"; do
	"$HOST_DIR/bin/mtype" -i "$BINARIES_DIR/sdcard.img@@1048576" "::/$file" > "$scratch/readback"
	cmp "$firmware/$file" "$scratch/readback"
done
echo "Verified firmware configuration and both overlays in sdcard.img"
