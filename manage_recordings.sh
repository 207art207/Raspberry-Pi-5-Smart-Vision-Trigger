#!/usr/bin/env bash
set -euo pipefail
umask 077

die() {
    printf 'Error: %s\n' "$*" >&2
    exit 1
}

project_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
ssh_conf="$project_dir/configs/ssh/ssh.conf"
captures_dir="$project_dir/captures-local"

[[ -r "$ssh_conf" ]] || die "Cannot read $ssh_conf"
unset SMARTVISION_SSH_PUBKEY
source "$ssh_conf"
: "${SMARTVISION_SSH_PUBKEY:?Set SMARTVISION_SSH_PUBKEY in configs/ssh/ssh.conf}"

private_key=${PI_KEY:-${SMARTVISION_SSH_PUBKEY%.pub}}
[[ -f "$private_key" && -r "$private_key" ]] || die "Cannot read private key $private_key"

printf '%s\n' \
    '1) Transfer recordings to this host' \
    '2) Delete recordings from the Raspberry Pi without copying'
read -r -p 'Choose [1/2]: ' action
[[ "$action" == 1 || "$action" == 2 ]] || die 'Choose 1 or 2.'

host=${1:-}
if [[ -z "$host" ]]; then
    read -r -p 'Raspberry Pi IPv4 address or hostname: ' host
fi
[[ "$host" =~ ^[[:alnum:]][[:alnum:].-]*$ ]] || die 'Invalid IPv4 address or hostname.'
pi="root@$host"

work=$(mktemp -d /tmp/smartvision-recordings.XXXXXXXX)
manifest="$work/SHA256SUMS"
ssh_opts=(
    -i "$private_key"
    -o IdentitiesOnly=yes
    -o PreferredAuthentications=publickey
    -o "ControlPath=$work/ssh"
)

cleanup() {
    if [[ -S "$work/ssh" ]]; then
        ssh "${ssh_opts[@]}" -O exit "$pi" >/dev/null 2>&1 || true
    fi
    rm -rf -- "$work"
}
trap cleanup EXIT

# Reuse one authenticated connection for SSH and SFTP
ssh -MNf -o ControlPersist=5m "${ssh_opts[@]}" "$pi"

# Collect published event files. Check the reservation once for each event
ssh -T "${ssh_opts[@]}" "$pi" sh -s > "$manifest" <<'PI_SH'
set -eu
set -o pipefail
export LC_ALL=C
cd /var/lib/smartvision

printf '%s\n' event_*.jpg event_*.avi |
    sed -nE 's/^(event_[0-9]{8}_[0-9]{6}_[0-9]+)\.(jpg|avi)$/\1/p' |
    sort -u |
    while IFS= read -r stem; do
        [ ! -e ".$stem.pending" ] || continue

        for file in "$stem.jpg" "$stem.avi"; do
            if [ -f "$file" ] && [ ! -L "$file" ]; then
                sha256sum "$file" || exit 1
            fi
        done
    done
PI_SH

if [[ ! -s "$manifest" ]]; then
    printf 'No completed event files on %s.\n' "$pi"
    exit 0
fi

count=0
while read -r digest file; do
    [[ "$digest" =~ ^[0-9a-f]{64}$ ]] || die 'Invalid remote checksum.'
    [[ "$file" =~ ^event_[0-9]{8}_[0-9]{6}_[0-9]+\.(jpg|avi)$ ]] ||
        die "Unexpected remote filename: $file"
    printf 'get /var/lib/smartvision/%s\n' "$file"
    count=$((count + 1))
done < "$manifest" > "$work/get.sftp"

if [[ "$action" == 1 ]]; then
    mkdir -p -- "$captures_dir"
    dest="$captures_dir/$(date '+%Y-%m-%d_%H-%M-%S')"
    mkdir -- "$dest" || die "Could not create a new transfer directory: $dest"

    printf 'Downloading %d files to %s\n' "$count" "$dest"
    cp -- "$manifest" "$dest/SHA256SUMS.partial"

    (
        cd -- "$dest"
        sftp -q -b "$work/get.sftp" "${ssh_opts[@]}" "$pi"
        sha256sum --check --strict SHA256SUMS.partial
        mv -- SHA256SUMS.partial SHA256SUMS
        sync -f .
    )

    printf 'Verified %d files in %s\n' "$count" "$dest"
    confirm=MOVE
else
    printf 'Selected %d files on %s for deletion without a backup:\n' "$count" "$pi"
    awk '{print "  " $2}' "$manifest"
    confirm=DELETE
fi

read -r -p "Type $confirm to remove these $count files from $pi, or press Enter to keep them: " answer
if [[ "$answer" != "$confirm" ]]; then
    printf 'Recordings kept on the Raspberry Pi.\n'
    exit 0
fi

# Recheck each file immediately before removing it
ssh -T "${ssh_opts[@]}" "$pi" '
    set -eu
    cd /var/lib/smartvision

    while read -r expected file; do
        if [ -e ".${file%.*}.pending" ] || [ -L "$file" ] || [ ! -f "$file" ]; then
            printf "Cleanup stopped at %s: busy, missing or replaced.\n" "$file" >&2
            exit 1
        fi

        actual=$(sha256sum "$file")
        if [ "${actual%% *}" != "$expected" ]; then
            printf "Cleanup stopped: %s has changed.\n" "$file" >&2
            exit 1
        fi

        rm "./$file"
    done
' < "$manifest"

printf 'Removed %d files from %s.\n' "$count" "$pi"
