#!/bin/sh
# Copy one HEX file onto the DFU disk of the Miniware MHP50 bootloader (the plate plugged in with A held) and
# print what the bootloader renamed it to. Exit 0 only for NAME.rdy (the file is in flash); NAME.err is a refusal and
# exits 1, so the next file of a sequence is not copied.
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
# A result left by an earlier copy of the same name would be read as this one's.
rm -f "$mnt/$name.rdy" "$mnt/$name.err"
cp "$hex" $mnt/
sync
umount $mnt

# After 700 ms without USB traffic the bootloader parses and writes the file (about 18 ms per 256-byte page), renames
# it and reconnects USB for 300 ms (docs/mhp50.md 1.7). Reading the disk while it parses may spoil its read of the
# file, so only sysfs is polled until the disk has gone and come back; then the result is read once.
gone=0
for _ in $(seq 300); do
    sleep 0.2
    if [ -z "$(dfu_dev)" ]; then
        gone=1
    elif [ $gone = 1 ]; then
        break
    fi
done
dev=$(dfu_dev)
if [ $gone = 0 ] || [ -z "$dev" ]; then
    echo "the DFU disk did not reconnect within 60 s after $name.hex" >&2
    exit 1
fi
sleep 1
mount -o ro "$dev" $mnt
result=$(ls $mnt | grep -i "^$name\." || true)
umount $mnt
case "$result" in
*.[rR][dD][yY]) echo "$result"; exit 0 ;;
*) echo "${result:-no $name.* on the disk}: the bootloader refused the file" >&2; exit 1 ;;
esac
