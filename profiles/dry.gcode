; Drying a board before it is soldered: IPC-1601 bakes a board at 100-125 C,
; and an hour is the practical least for a small one on a plate that heats
; it from below only.
P001 Dry 110C 1h
P150 D3
K203 S110 M3        ; up to 110 C in three minutes
K107 S110 M60       ; hold it there for an hour
K150                ; the board is dry
