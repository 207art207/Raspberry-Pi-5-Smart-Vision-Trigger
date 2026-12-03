#!/bin/sh
set -eu

target=${1:?Buildroot must pass the target root filesystem}
for binary in usr/bin/gpiodetect usr/bin/gpioinfo usr/bin/gpiomon \
		usr/bin/v4l2-ctl usr/bin/media-ctl usr/bin/ssh-keygen \
		usr/bin/smartvisiond usr/sbin/sshd usr/libexec/sftp-server; do
	if [ ! -x "$target/$binary" ]; then
		echo "Missing from the target root filesystem: /$binary" >&2
		exit 1
	fi
done

for file in usr/lib/systemd/system/smartvisiond.service \
		usr/lib/udev/rules.d/99-smartvision.rules \
		usr/lib/systemd/system-preset/50-smartvisiond.preset; do
	if [ ! -f "$target/$file" ]; then
		echo "Missing from the target root filesystem: /$file" >&2
		exit 1
	fi
done

sshd_unit=/usr/lib/systemd/system/sshd.service
test -f "$target$sshd_unit"
wants="$target/etc/systemd/system/multi-user.target.wants"
mkdir -p "$wants"
ln -snf "$sshd_unit" "$wants/sshd.service"

authorized_keys="$target/root/.ssh/authorized_keys"
wifi_conf="$target/etc/wpa_supplicant/wpa_supplicant-wlan0.conf"
wifi_network="$target/etc/systemd/network/25-wlan0.network"
wifi_service="$wants/wpa_supplicant@wlan0.service"
wifi_unit=/usr/lib/systemd/system/wpa_supplicant@.service
wifi_preset="$target/etc/systemd/system-preset/49-smartvision-wifi.preset"

if [ -n "${SMARTVISION_SSH_PUBKEY:-}" ]; then
	test -f "$SMARTVISION_SSH_PUBKEY" && test -s "$SMARTVISION_SSH_PUBKEY" || {
		printf 'Invalid SSH public key file: %s\n' "$SMARTVISION_SSH_PUBKEY" >&2
		exit 1
	}
	install -d -m 0700 "$target/root/.ssh"
	install -m 0600 "$SMARTVISION_SSH_PUBKEY" "$authorized_keys"
else
	rm -f "$authorized_keys"
fi

if [ -n "${SMARTVISION_WPA_CONF:-}" ]; then
	test -f "$SMARTVISION_WPA_CONF" && test -s "$SMARTVISION_WPA_CONF" || {
		printf 'Invalid Wi-Fi config file: %s\n' "$SMARTVISION_WPA_CONF" >&2
		exit 1
	}
	test -f "$target$wifi_unit"
	install -D -m 0600 "$SMARTVISION_WPA_CONF" "$wifi_conf"

	install -d -m 0755 "$target/etc/systemd/network"
	cat > "$wifi_network" <<'EOF'
[Match]
Name=wlan0

[Network]
DHCP=yes
EOF
	chmod 0644 "$wifi_network"

	install -d -m 0755 "$target/etc/systemd/system-preset"
	cat > "$wifi_preset" <<'EOF'
enable wpa_supplicant@.service wlan0
disable wpa_supplicant.service
EOF
	chmod 0644 "$wifi_preset"
else
	rm -f "$wifi_conf" "$wifi_network" "$wifi_service" "$wifi_preset"
fi
