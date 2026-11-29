#!/bin/sh
# Print decompiled function(s) by entry address. Usage: scripts/fn.sh VER 0801b14c [...]
V=$1; shift
D=$(cd "$(dirname "$0")/.." && pwd)/out/$V/decomp.c
for a in "$@"; do
  a=$(echo "$a" | tr 'A-F' 'a-f' | sed 's/^0x//')
  awk -v A="$a" 'BEGIN{p=0} /^\/\/ ===== /{p=($3==A)} p' $D
done
