; A program with a typo in it, so that the prototype shows the row of a file
; the plate rejected and the message that goes with it; the plate rejects the
; whole file on the first line whose arguments do not check out (fw/app/profile.c).
P001 Rework 200C
K203 S200 S60       ; the typo: S twice, where the second one was to be C
K107 S200 C60
M200 S100
K201 S60
