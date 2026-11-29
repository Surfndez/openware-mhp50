#!/bin/sh
# Copy one HEX file onto the DFU disk of the Miniware MHP50 bootloader (the plate plugged in with A held) and
# print what the bootloader renamed it to. Exit 0 only for NAME.rdy (the file is in flash); any other extension
# (.ERR, .NOT) is a refusal and exits 1, so the next file of a sequence is not copied.
# Runs as root on the host the plate is plugged into. Usage: dfu.sh FILE.hex
set -eu

hex=$1
name=$(basename "$hex" .hex)
mnt=/mnt/mhp50_dfu

dfu_dev() {
    lsblk -rno PATH,LABEL | awk '$2 == "MHP50_DFU" { print $1; exit }'
}

dev=$(dfu_dev)
if [ -z "$dev" ]; then
    echo "no MHP50_DFU disk: plug the plate in with A held" >&2
    exit 1
fi
mkdir -p $mnt
mount "$dev" $mnt
# An older NAME.rdy would clash with the rename; a .ERR stays, the TS1C bootloader of the same vendor refused the
# next file again when the .ERR before it was deleted (ts1c_fw docs/station.md 1.5).
rm -f "$mnt/$name.rdy" "$mnt/$name.hex"
cp "$hex" $mnt/
sync
umount $mnt

# The bootloader takes the file, renames it and restarts its disk; look until the .hex is gone.
for _ in $(seq 60); do
    sleep 1
    dev=$(dfu_dev)
    [ -n "$dev" ] || continue
    mount -o ro "$dev" $mnt 2>/dev/null || continue
    result=$(ls $mnt | grep -i "^$name\." || true)
    umount $mnt
    case "$result" in
    *.[hH][eE][xX] | "") ;;
    *.[rR][dD][yY]) echo "$result"; exit 0 ;;
    *) echo "$result: the bootloader refused the file" >&2; exit 1 ;;
    esac
done
echo "the bootloader did not rename $name.hex in 60 s" >&2
exit 1
