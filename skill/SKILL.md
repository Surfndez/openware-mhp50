---
name: openware-mhp50
description: Drive a Miniware MHP50 hot plate running the openware-mhp50 firmware over USB without looking at it - read its screen and log, list and move files on its disk, write a G-code heating profile, start and stop a run, flash it, and recover it. Load it for any work on or with this firmware, and on "MHP50", "hot plate", "mhp50.py", "RUNLOG.TXT", "gcode profile for the plate", "the plate does not answer", "flash the plate".
---

# Working with an MHP50 on the openware-mhp50 firmware

The plate has two buttons, a 160 x 80 screen and no other controls. This firmware adds a command channel that gives
an agent everything a person at the plate has: it presses the buttons, reads what the screen shows, takes files off
the plate's disk and puts them back, and reads the log of the last heating run. Nothing here needs eyes on the
device. The channel is text commands in the shape of SCPI on a USB serial port (and the same over Bluetooth, for the
phone app); every command, answer and error is in `fw/app/scpi.h`.

`tools/mhp50.py` in the repository is the client (pyserial). It talks to the application; the loader answers on the
same USB id with the commands it has, which is how a plate with a broken application is reflashed - `info` says which
of the two picked up. One client holds the port at a time: while `log -f` runs, another command is refused.

## Reaching the plate

The plate must be powered and plugged into USB of the machine the client runs on. `make help` lists the targets; they
run the client on this computer, or over ssh on the machine the plate is plugged into when `local.mk` sets
`BENCH_HOST = user@host`. Check `local.mk` first - a plate on another host answers nothing locally.

```
make info                      # what is running: loader or application, image id
make log                       # the text log of the plate, newest last
make log-follow                # the same, following
make press BUTTON=a LONG=1     # press a button: a is the left one, b the right
make flash                     # build the application and write it through the loader
make fault                     # the record of the last crash, if any
```

Behind them: `tools/mhp50.py info|log [-f]|press a|b [--long]|ls|get NAME|put FILE [--as NAME]|format
--delete-all-files|read|spi-read|dump|flash|flash-loader|reset [--loader]|fault [--clear]`, and
`tools/mhp50.py scpi "LINE"...` for any line of `fw/app/scpi.h` - `scpi "MEAS?"` answers in one line what the plate
is doing: the run, the module, the temperature, the setpoint, the power, the input, the title and the message bar of
the screen.

## Reading the screen without seeing it

Every time the screen changes, the firmware writes one line of the log describing it: which screen, the title, the
message bar, the big number, and the rows or the chart. That line is the screen. Example of a run:

```
174 s: scr run stop | Stock reflow 3/3 | Reaching 165C stops 4:59 | 140C | chart 73 cols, 2 s/col, 20-180C
```

`scr run stop` means the screen is the running program and the right button offers stop. The screens themselves, what
each one shows and what the four presses do are in `docs/UI.md`; the pictures there are drawn by the firmware's own
code (`make screens`), so they match what the glass shows.

The regulator writes a line a period (`reg: T 129.8 set 130.6 ...`), the sensors every 10 s, the accelerometer every
10 s, and `module: ...` whenever what is in the socket changes - the log is the only place the identified module
shows, `info` does not carry it. The RAM log is a 1 KB ring - about six seconds of a heating run - so for anything longer use `log -f` while it
happens, or take `RUNLOG.TXT` off the disk afterwards.

## The disk

The plate carries a FAT volume in its external flash, the same one the stock firmware shows as a USB disk. What lives
there:

- `*.gcode` - heating profiles. The firmware reads every one at boot and after a write, parses it and puts it in the
  list on the screen; a file that does not parse is shown as bad with the line number.
- `RUNLOG.TXT` - the log of the last heating run, written as it goes. It holds about 49 minutes of a run; a longer
  run keeps its beginning and its last 20-25 seconds, with a line in the file saying the middle is missing.
- Anything else the owner put there, `CONFIG.TXT` of the stock firmware among it. Leave those files alone.

```
mhp50.py ls                        # what is on the volume, and which files parse as profiles
mhp50.py get RUNLOG.TXT -o run.txt # take a file off the plate
mhp50.py put reflow.gcode          # put a file on it (--as NAME to rename)
```

The volume has one owner at a time, and by default it is the plate: a computer plugged in sees the plate, but no
medium at all, the way an empty card reader answers. The owner of the plate hands the volume to a computer by
entering the disk mode on the plate itself (the last row of the settings, held), and takes it back by leaving the
mode, at which point the plate reads the volume again and the files the computer copied appear in the list. From
here the mode is reachable too, by pressing the buttons over USB (`press`), which is worth doing only on a machine
where the volume can then be mounted; `put` needs no mode and is the usual way. An upload or a format over this
protocol is refused while the plate is in the mode or while it heats, and the log says so.

`mhp50.py format --delete-all-files` rewrites the volume into the stock layout. It destroys every file on the plate,
which is why the flag is spelled out; take what matters off with `get` first. Use it when the free space is in
pieces (the log of a run needs one contiguous block) or after a host left rubbish behind.

## Writing a profile

A profile is G-code, a subset of the Ukuetis kiln dialect. The full format with every argument is in
`fw/app/profile.h`; the commands are:

| Command | What it does |
| --- | --- |
| `P001 <name>` | the name shown in the list; the rest of the line up to `;` |
| `K203 S<C> [H M C]` | ramp the setpoint to S over the sum of the times given |
| `K203 S<C> R<C per hour>` | ramp at a rate; `R0` jumps at once |
| `K107 S<C> [H M C]` | jump to S and hold it for the time given |
| `K201 S<C>` | heater off until the plate is at most S, then go on |
| `M200 S<0..100>` | fan speed in percent, never below the module's own curve |
| `M150 R<0..255> G<..> B<..>` | the RGB LED |
| `K150` | a beep |
| `P150 D<C>` or `P150 P<%>` | tolerance of the waits, 2.0 C by default |
| `P151 C<s>`, `P152 C<s>` | settle of a ramp step (5 s) and before a hold counts (20 s) |

A heating step does not end on time alone: it ends when the plate has held the target inside the tolerance for the
settle. A step that cannot reach its target gives up after its planned time plus 300 s plus its settle, and the run
stops with `Step N was too slow`. Anything the firmware does not know is skipped, as the kiln controller does; a
command it does know but cannot parse rejects the whole file with its line number.

An example, lead-free solder on a plate:

```
P001 Lead-free 245C
P150 D3
K203 S150 C90       ; preheat to 150 C
K203 S180 C90       ; soak, the flux works
K203 S245 C70       ; up to the peak, through the melting point
K107 S245 C45       ; hold the peak
K150                ; the board is soldered
M200 S100           ; the fan up, the heater off from here on
K201 S60            ; wait until the plate is down to 60 C
```

## Heating

**Heat only on the owner's explicit word for that step.** A plate at 245 C is a real hazard in a room with a person
in it; nothing in this file is a licence to start one.

When the word is given, a long press of the right button starts what is selected (`make press BUTTON=b LONG=1`), and
the same press stops it. The row of manual heating is the exception: a long right there only opens the choice of a
temperature, and the heating starts with the next long right, on a preset row (100 C by default) or on the screen of
manual heating behind "Set by hand". The firmware refuses a start it knows will not work and says why on the screen: an adapter
in the socket whose tip does not read (`Tip sensor is open`, `Tip is too hot to read`), a program selected with an iron
adapter in the socket (`Programs need a plate`), power from USB-C with no PD contract of 8 V or more
(`USB power cannot heat`), an input below 8 V (`Power too low to heat`), an empty socket
(`Put a plate on to start`). Two more are only found at the press
itself, when the plate is measured and the accelerometer asked, and they answer in red on the screen the start came
from: a silent accelerometer (`Tilt sensor is dead`, a plate only) and a heater resistance outside its window
(a plate 2.00-10.00 ohm, an iron adapter the window of its class: SA80 4.00-6.50 ohm, the others 2.00-6.50)
(`No plate contact`; `No tip contact` for an iron adapter).

The command channel starts and stops the same runs: `TEMP <C>` and `HEAT ON` for constant temperature,
`PROG:RUN "<file>"` for a profile, `HEAT OFF` to stop either. A refused start leaves `-221,"<the words of the screen>"`
in the error queue (`SYST:ERR?`); `MEAS?` carries `BLOCK`, the reason a start would be refused right now, before trying.

The protections stop a run on their own and show the reason until the next start: `Lost the plate`, `Tipped over`,
`Too hot inside`, `Power dropped`, `Tilt sensor went quiet`, `The plate was removed`, `The plate was changed`; an iron adapter adds `Lost the tip`,
`Tip sensor went quiet`, `Tip too hot to read`, and says `The iron was removed` / `The iron was changed`. There is no time limit in
constant temperature - it heats until it is stopped.

## What never to do

- Never write the 1-Wire EEPROM of a plate: it carries the plate's identity, and the firmware only reads it.
- Never write the external flash outside the volume (0x400000-0x5FFFFF): the loader of the stock firmware and its
  DFU disk live below it.
- Never touch PC0, PC1 and PC2. The firmware does not drive them; the stock uses them for its own purposes.
- Do not flash or reset the plate while it heats. Stop the run first.
- Do not format the volume to fix something unrelated: the owner's profiles and settings go with it.

## When the plate stops answering

`mhp50.py fault` prints the record of the last crash (the application writes one into RAM that survives a reset and
jumps to the loader). `mhp50.py reset --loader` brings the plate up in the loader, where `flash` always works even if
the application is broken; `mhp50.py reset` starts the application again. A plate that answers nothing at all is
either unpowered or its USB is on another host - check `local.mk` and the cable before anything else.
