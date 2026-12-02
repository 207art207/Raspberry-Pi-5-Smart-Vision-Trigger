#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
EXT="$PROJECT_DIR/br2-external"
WORK_DIR="$HOME/.local/state/smartvision-rpi5"
BR="$WORK_DIR/buildroot-2026.08.2"
OUT="$WORK_DIR/buildroot-smartvision-rpi5"

SSH_CONF="$PROJECT_DIR/configs/ssh/ssh.conf"

if [[ ! -r "$SSH_CONF" ]]; then
    printf 'Cannot read SSH config: %s\n' "$SSH_CONF" >&2
    exit 1
fi

# Require ssh.conf to set the key path even if exported one
unset SMARTVISION_SSH_PUBKEY
source "$SSH_CONF"
SSH_PUBKEY="${SMARTVISION_SSH_PUBKEY:?Set SMARTVISION_SSH_PUBKEY in $SSH_CONF}"

WPA_CONF="${SMARTVISION_WPA_CONF:-$PROJECT_DIR/configs/wifi/wpa_supplicant-wlan0.conf}"

for file in "$SSH_PUBKEY" "$WPA_CONF"; do
    if [[ ! -f "$file" || ! -r "$file" || ! -s "$file" ]]; then
        printf 'Expected a readable, non-empty regular file: %s\n' "$file" >&2
        exit 1
    fi
done

test -f "$EXT/configs/smartvision_rpi5_defconfig"
install -d -m 0700 "$WORK_DIR"
mkdir -p "$OUT"

if [[ ! -d "$BR/.git" ]]; then
    git clone --depth 1 --branch 2026.08.2 \
        https://gitlab.com/buildroot.org/buildroot.git "$BR"
fi

# Кeused checkout must still point to the pinned release
git -C "$BR" describe --tags --exact-match --match 2026.08.2 HEAD
git -C "$BR" rev-parse HEAD

make -C "$BR" O="$OUT" BR2_EXTERNAL="$EXT" smartvision_rpi5_defconfig

# Kconfig can drop requested options when their dependencies are unmet
for option in \
    BR2_TOOLCHAIN_EXTERNAL_BOOTLIN_AARCH64_GLIBC_BLEEDING_EDGE \
    BR2_TOOLCHAIN_HEADERS_AT_LEAST_5_15 \
    BR2_PACKAGE_LIBGPIOD2 \
    BR2_PACKAGE_LIBGPIOD2_TOOLS \
    BR2_PACKAGE_SMARTVISIOND \
    BR2_PACKAGE_BRCMFMAC_SDIO_FIRMWARE_RPI \
    BR2_PACKAGE_BRCMFMAC_SDIO_FIRMWARE_RPI_WIFI \
    BR2_PACKAGE_WIRELESS_REGDB \
    BR2_PACKAGE_WPA_SUPPLICANT \
    BR2_PACKAGE_WPA_SUPPLICANT_NL80211 \
    BR2_PACKAGE_WPA_SUPPLICANT_CLI; do
    if ! grep -Fxq "$option=y" "$OUT/.config"; then
        printf 'Expected %s=y in %s\n' "$option" "$OUT/.config" >&2
        exit 1
    fi
done

# The post-build hook installs the public key and Wi-Fi config into the rootfs
SMARTVISION_SSH_PUBKEY="$SSH_PUBKEY" SMARTVISION_WPA_CONF="$WPA_CONF" \
    make -C "$OUT" 2>&1 | tee "$OUT/build.log"

test -s "$OUT/images/sdcard.img"
ls -lh "$OUT/images/"{Image,boot.vfat,rootfs.ext4,sdcard.img}
sfdisk -l "$OUT/images/sdcard.img"

# mtools uses the FAT partition's byte offset (1 MiB in genimage.cfg)
"$OUT/host/bin/mdir" -i "$OUT/images/sdcard.img@@1048576" ::/overlays/imx219.dtbo
"$OUT/host/bin/mdir" -i "$OUT/images/sdcard.img@@1048576" ::/overlays/smartvision-vl53l0x.dtbo
