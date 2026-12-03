#!/usr/bin/env bash
set -euo pipefail

project_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
work_dir="$HOME/.local/state/smartvision-rpi5"
out="$work_dir/buildroot-smartvision-rpi5"
images="$out/images"
usb_image="$images/smartvision-usb.img"

# USB builds share the Buildroot package cache and staging directories
install -d -m 0700 "$work_dir"
exec 9>"$work_dir/.usb-build.lock"
flock 9

# Buildroot does not automatically resync previously built local package
if [[ -f "$out/Makefile" && -f "$out/.config" ]]; then
	make -C "$out" BR2_EXTERNAL="$project_dir/br2-external" smartvisiond-dirclean
fi
"$project_dir/buildroot_wifi_ssh_start.sh"

scratch=$(mktemp -d "$images/.usb-build.XXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
image="$scratch/smartvision-usb.img"
cp --reflink=auto -- "$images/sdcard.img" "$image"

# The DOS partition table in genimage.cfg has the ext4 root on partition 2
disk_id=$(cut -c1-8 /proc/sys/kernel/random/uuid)
sfdisk --disk-id "$image" "0x$disk_id"
partuuid="${disk_id}-02"

# The firmware reads cmdline.txt from the FAT partition at offset 1 MiB
fat="${image}@@1048576"
mtools="$out/host/bin"
"$mtools/mtype" -i "$fat" ::/cmdline.txt > "$scratch/cmdline.sd"
sed -E "s#(^|[[:blank:]])root=/dev/mmcblk0p2([[:space:]]|$)#\1root=PARTUUID=$partuuid\2#" \
	"$scratch/cmdline.sd" > "$scratch/cmdline.txt"
if cmp -s "$scratch/cmdline.sd" "$scratch/cmdline.txt"; then
	printf 'Expected root=/dev/mmcblk0p2 in the SD image cmdline.txt\n' >&2
	exit 1
fi
"$mtools/mcopy" -o -i "$fat" "$scratch/cmdline.txt" ::/cmdline.txt

if [[ $(sfdisk --disk-id "$image") != "0x$disk_id" ]]; then
	printf 'USB image disk ID verification failed\n' >&2
	exit 1
fi
"$mtools/mtype" -i "$fat" ::/cmdline.txt > "$scratch/cmdline.readback"
cmp "$scratch/cmdline.txt" "$scratch/cmdline.readback"

# Publish only after both the partition identifier and boot arguments verify
mv -fT -- "$image" "$usb_image"
printf 'USB image ready (root=PARTUUID=%s)\n%s\n' "$partuuid" "$usb_image"
