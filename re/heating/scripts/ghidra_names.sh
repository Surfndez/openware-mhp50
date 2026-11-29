#!/bin/sh
# Re-apply names/prototypes and re-export: scripts/ghidra_names.sh VER  (uses names$VER.tsv)
V=$1; R=$(cd "$(dirname "$0")/.." && pwd)
export JAVA_HOME=/opt/homebrew/opt/openjdk@21
/opt/homebrew/Cellar/ghidra/12.1.4/libexec/support/analyzeHeadless $R/ghidra mhp$V \
  -process app$V.bin -noanalysis -scriptPath $R/scripts/ghidra \
  -postScript MHPNames.java $R/names$V.tsv \
  -postScript MHPExport.java $R/out/$V > $R/out/$V/ghidra_names.log 2>&1
grep -E 'renamed|no function|ERROR' $R/out/$V/ghidra_names.log
