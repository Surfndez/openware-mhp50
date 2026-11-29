#!/bin/sh
# Disassemble VER binary range: scripts/dis.sh VER START END  (hex addresses)
V=$1; S=$2; E=$3
arm-none-eabi-objdump -D -b binary -m arm -M force-thumb --adjust-vma=0x08010000 \
  --start-address=0x$S --stop-address=0x$E $(cd "$(dirname "$0")/.." && pwd)/bin/app$V.bin | tail -n +7
