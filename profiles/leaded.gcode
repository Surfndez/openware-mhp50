; Leaded solder paste Sn63Pb37, which melts at 183 C, on the plate.
; The windows this sits in the middle of: soak 140-170 C for 60-90 s,
; peak 205-225 C, 30-60 s above the melting point, ramp at most 2 C/s.
P001 Leaded 215C
P150 D3
M150 R255 G80 B0    ; amber: warming up
K203 S120 C80       ; preheat to 120 C
K203 S160 C80       ; soak 120 -> 160 C
M150 R255 G0 B0     ; red: the solder is about to melt
K203 S215 C60       ; through the melting point up to the peak
K107 S215 C40       ; hold the peak, 40 s of melted solder
K150                ; the board is soldered
M150 R0 G0 B255     ; blue: the heater is off, it cools from here on
M200 S100           ; the fan up
K201 S60            ; wait until the plate is down to 60 C
K150                ; cool enough to pick up
M200 S0             ; the fan back to the curve of the module
