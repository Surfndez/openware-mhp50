#!/bin/sh
# Usage: scripts/ghidra_run.sh VER   (VER = 302|201|101); run from re/heating
# Imports bin/appVER.bin at 0x08010000 (Cortex-M3), applies MHPSetup (SFR labels, SRAM image, vectors),
# auto-analysis, then MHPExport -> out/VER/{functions.tsv,sfr_xrefs.tsv,decomp.c}
V=$1; R=$(cd "$(dirname "$0")/.." && pwd)
UI=$R/bin/ui201.bin; [ "$V" = 302 ] || UI=-
export JAVA_HOME=/opt/homebrew/opt/openjdk@21
/opt/homebrew/Cellar/ghidra/12.1.4/libexec/support/analyzeHeadless $R/ghidra mhp$V \
  -import $R/bin/app$V.bin -overwrite -loader BinaryLoader -loader-baseAddr 0x08010000 \
  -processor ARM:LE:32:Cortex -scriptPath $R/scripts/ghidra \
  -preScript MHPSetup.java $R/ref/sfr.csv $R/bin/ram$V.bin $UI \
  -postScript MHPExport.java $R/out/$V > $R/out/$V/ghidra.log 2>&1
echo done $V
