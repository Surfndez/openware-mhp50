#!/usr/bin/env python3
"""Callers / callees from Ghidra functions.tsv. Usage: callers.py VER ADDR [ADDR...]  (prints callers and callees)"""
import sys
V = sys.argv[1]
rows = [l.rstrip('\n').split('\t') for l in open(__import__('os').path.join(__import__('os').path.dirname(__file__), '..', 'out', V, 'functions.tsv'))]
name = {r[0]: r[1] for r in rows}
for a in sys.argv[2:]:
    a = a.lower().replace('0x', '').zfill(8)
    print('==', a, name.get(a))
    print('  callers:', ' '.join(r[0] for r in rows if a in r[4].split()))
    callee = [r[4].split() for r in rows if r[0] == a]
    print('  callees:', ' '.join(callee[0]) if callee else '-')
