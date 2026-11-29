#!/bin/sh
# Usage: sh fn.sh OUTDIR ADDR... — print decompiled functions at ADDR (8 hex digits, lowercase) from OUTDIR/decomp.c
D=$1/decomp.c; shift
for a in "$@"; do awk -v A="x$a" 'BEGIN{p=0} /^\/\/ ===== /{p=(("x" $3)==A)} p' $D; done
