#!/bin/sh
# Usage: sh fn.sh ADDR... — print decompiled bootloader functions at ADDR (8 hex digits, lowercase) from out/named/decomp.c (names applied) or out/decomp.c
D=$(dirname "$0")/out/named/decomp.c; [ -f "$D" ] || D=$(dirname "$0")/out/decomp.c
for a in "$@"; do awk -v A="x$a" 'BEGIN{p=0} /^\/\/ ===== /{p=(("x" $3)==A)} p' "$D"; done
