# Usage: python3 -I callers.py OUTDIR ADDR... — list callers of each function (from functions.tsv)
import sys
rows=[l.rstrip('\n').split('\t') for l in open(sys.argv[1]+'/functions.tsv')]
for a in sys.argv[2:]:
    a=a.lower().zfill(8)
    print(a, '<-', ' '.join(r[0]+'('+r[1]+')' for r in rows if a in r[4].split()))
