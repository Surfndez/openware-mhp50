; Lead-free solder paste SAC305, which melts at 217 C, on the plate.
; The windows this sits in the middle of: soak 150-200 C for 60-120 s,
; peak 235-250 C, 30-90 s above the melting point, ramp at most 3 C/s.
P001 Lead-free 245C
P150 D3             ; 3.0 C, wider than the overshoot at a step boundary
M150 R255 G80 B0    ; amber: warming up
K203 S150 C90       ; preheat to 150 C, about 1.4 C/s
K203 S180 C90       ; soak 150 -> 180 C, the flux does its work
M150 R255 G0 B0     ; red: the solder is about to melt
K203 S245 C70       ; through the melting point up to the peak
K107 S245 C45       ; hold the peak, 45 s of melted solder
K150                ; the board is soldered
M150 R0 G0 B255     ; blue: the heater is off, it cools from here on
M200 S100           ; the fan up
K201 S60            ; wait until the plate is down to 60 C
K150                ; cool enough to pick up
M200 S0             ; the fan back to the curve of the module
