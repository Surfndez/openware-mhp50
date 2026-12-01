<p align="center"><img src="docs/logo.svg" alt="OpenWare" width="480"></p>

# openware-mhp50

Open firmware for the Miniware MHP50 mini hot plate (CH32F208WBU6). The stock firmware is taken apart in
`docs/mhp50.md`; the goal and the owner's decisions are in `docs/SPEC.md`.

OpenWare is a project to rewrite the bad firmware of Miniware's excellent hardware. Its other firmware:
[openware-ts1c](https://github.com/vvzvlad/openware-ts1c) for the TS1C cordless soldering station and its iron.

Right now the repository holds a permanent USB loader and an application. It identifies the module in the socket (the
plates by their 1-Wire EEPROM, the iron adapters by PA3) and reads the temperatures by the stock formulas. Any module
works in one of two modes: a constant temperature set with the buttons (5 °C a press), or a G-code profile picked from
the files on the plate's USB disk. A profile walks the setpoint by time and drives the fan (`M200`, never below the
stock curve), the RGB LED (`M150`) and the buzzer (`K150`). The plates heat in both modes with the stock's heater and
regulator, from the DC jack (8 V or more) or from a USB-PD charger; the iron adapters do not heat yet. The stock's
protections stop the heating: no plate (the thermocouple open, or the heater resistance outside 2–7 Ω), the plate
tilted over 30°, the module body above 80 °C, the input below 8 V (or a dip below 4.5 V); the stock's time limit in
constant temperature is left out on purpose, it heats until stopped. The plate talks USB-PD to a charger on its
USB-C, asks for the most powerful fixed profile up to 20 V and heats on what it is granted, within the power of the
contract. To the computer the application is the stock
USB disk `MHP50_APP` (the same volume in the plate's external flash), where the profiles go — in the disk mode, which
is entered from the settings for as long as it takes to copy a file; outside it the computer sees no medium and the
volume belongs to the plate, so the two never write it at once. It keeps a crash record and writes what the screen
shows into a log, and the log of the last run also lands on that disk as `RUNLOG.TXT`, written as the run goes, so a
computer plugged in afterwards sees what happened. Both show up on USB as 1209:0003; `tools/mhp50.py` talks to them
(`info`, `flash`, `log`, `fault`, `press`, `ls`, `get`, `put` and `format` for the files on the disk, memory and
W25Q64 reads). The loader is installed once through the stock Miniware DFU disk at 0x08010000; after that the
application (0x08012000) is flashed over USB with `make flash`, without any button.

## Try the interface without a plate

[The emulator](https://vvzvlad.github.io/openware-mhp50/emulator/) is this firmware itself, built for WebAssembly
and put inside a drawing of the plate: the screen is drawn by the same C that drives the panel, the two buttons at
the sides are the real ones, and the plate, its sensors and the power supply are a model, so nothing gets hot. It is
one file, `docs/emulator/index.html`, which opens from a disk as well: `make emulator` builds it with emscripten.

## The screen

The two buttons have nothing written on them, so the screen says what they do: an icon at each edge for a tap and
another under it for a hold, with a Morse dot or dash beneath each one. Three rules cover every screen - a tap
moves, a hold on the left opens what is selected and goes back, a hold on the right does what the selected row is
for: it starts and stops the heating, opens the settings, opens a value for editing and enters the disk mode.

Home is the list: its first row is heating by hand, the rows under it are the profiles on the disk, and the last
one is the settings - backlight, buzzer, the power limit of the DC jack, a thermocouple offset, a limit for
USB-PD, where 0 means the whole power of the contract, and the tilt sensor, which can be turned off when a plate
that is not level is the point. They live in a flash page of their own, so they survive
both a restart and a firmware update. The last row of the settings is not a value but the way into the disk mode.

<img src="docs/screens/list_home.png" width="320">

A running profile draws what it planned against what the plate is doing - the dotted curve is the plan, whole from
the first second, and the solid line is the measurement over it - with the temperature as the one big number and
what the run is doing at the bottom.

<img src="docs/screens/program_run.png" width="320">

Every screen is in `docs/UI.md`, and the pictures there are drawn by the firmware's own drawing code on a computer
(`make screens`), so they are what the glass shows, not mock-ups.

## Build

Needs `arm-none-eabi-gcc`, Python 3 and `curl`. The first build downloads three CH32F20x headers of the
WCH EVT into `vendor/wch/` (see License).

```
make loader     # build/loader/mhp50_loader.hex, in the form of the stock Miniware hex
make app        # build/app/mhp50_app.hex
```

Settings of one checkout go into `local.mk`, which is not committed: `CROSS=/path/to/arm-none-eabi-` if the compiler is
not on `PATH`, `BENCH_HOST=user@host` if the plate is plugged into another computer.

## On the plate

The targets run the tools on this computer, which then needs Python 3 with `pyusb`, or over ssh on `BENCH_HOST` when
it is set: `rsync` and `ssh` here, Python 3 there, and the targets put `pyusb` into a venv on that host themselves.
`make stock` needs `unzip`. `make install` and `make stock` mount the DFU disk with `tools/dfu.sh`, which needs Linux
and root; elsewhere copy the hex onto the `MHP50_DFU` disk by hand.

```
make install    # once, plate plugged in with A held: copy the loader onto the MHP50_DFU disk; then replug without buttons
make flash      # build the app and flash it over USB through the loader
make info       # loader or app, build id
make log        # the application log kept in RAM (make log-follow keeps following it)
make fault      # the recorded crash of the application, if any
make press BUTTON=a LONG=1   # press a button of the plate over USB, here a long A
make dump       # bootloader, option bytes, UID and W25Q64 into vendor/miniware/dump/ (the app must run)
make stock      # plate plugged in with A held: the stock APP V3.02 and UI V2.01 back
```

`make help` lists the targets.

## Heating profiles

A profile is a text file with the extension `.gcode` on the plate's USB disk. The firmware reads every one of them
when it starts and after anything writes to the disk, and puts it in the list on the screen under the name given by
`P001`; a file that does not parse is shown in red with the line to blame. `profiles/` in this repository holds
three to start from: lead-free paste, leaded paste and drying a board.

The dialect is the part of the Ukuetis kiln controller's G-code that fits a hot plate. One command a line,
everything after `;` is a comment, temperatures in whole degrees C, and `H`, `M` and `C` in a time argument are
hours, minutes and seconds, which add up (`K107 S165 M1 C30` holds for 90 seconds).

| Command | What it does |
| --- | --- |
| `P001 <name>` | the name of the profile, the rest of the line; it is what the list shows |
| `K203 S<C> [H<h>] [M<min>] [C<s>]` | walk the setpoint to S over the time given |
| `K203 S<C> R<C per hour>` | walk it at a rate; `R0` puts it there at once |
| `K107 S<C> [H<h>] [M<min>] [C<s>]` | put the setpoint at S and hold it for the time given |
| `K201 S<C>` | heater off until the plate has cooled to S, then carry on |
| `M200 S<0..100>` | the fan, in percent; never below the curve the module's own sensor asks for |
| `M150 R<0..255> G<0..255> B<0..255>` | the RGB LED; a letter left out is 0 |
| `K150` | a beep |
| `P150 D<C>` or `P150 P<%>` | how close to the target counts as reached; 2.0 C by default |
| `P151 C<s>` | how long a ramp step has to stay that close before it ends; 5 s by default |
| `P152 C<s>` | the same before a hold starts counting its time; 20 s by default |
| `P106 S<C>` | the highest setpoint the profile is allowed to ask for |

A command the firmware does not know is skipped, the way the kiln controller skips what is not for it, so a file
written for an oven runs here without its oven lines. A command it does know but cannot read rejects the whole file,
and the screen names the line.

**Time is a pace, not a promise.** `K203` moves the setpoint along the time given, but the step does not end until
the plate itself has held the target inside the tolerance for the settle of `P151`; a hold starts counting only
after the plate has been that close for the settle of `P152`. So a profile takes at least its planned time and
usually a little more, and the time left on the screen is a promise of no sooner. A step that cannot get there gives
up after its planned time plus 300 seconds plus its settle: the run stops, the heater goes off, the plate beeps and
the screen says which step was too slow. `K201` waits with the heater off and has no limit.

A step that starts with the plate already above its target by more than the tolerance plus 10 C is a cooling step:
it runs by time alone, because waiting for a hot plate to fall to a setpoint it is not heating towards would stall
the whole profile.

Here is the lead-free profile of `profiles/`, which is what a reflow looks like end to end:

```gcode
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
```

The numbers are the middle of the windows the paste makers give: soak 150-200 C for 60-120 s, peak 235-250 C and
30-90 s above the melting point of SAC305, which is 217 C. The leaded profile sits in the windows of Sn63Pb37
(melting point 183 C, peak 205-225 C), and the drying one bakes at 110 C, inside the 100-125 C that IPC-1601 gives
for getting the moisture out of a board.

Profiles travel over USB without the DFU disk: `tools/mhp50.py put profiles/leadfree.gcode` puts one on the plate,
`ls` lists what is there and says which files parse, and `get` takes one back.

## License

The code in this repository is under the MIT license, see `LICENSE`. The Terminus font in `vendor/fonts/` (and
`fw/app/fonts.c`, generated from it by `make fonts`) is under the SIL Open Font License 1.1, see
`vendor/fonts/Terminus-OFL.TXT`. FatFs in `vendor/fatfs/` is by ChaN under his own open license, see
`vendor/fatfs/LICENSE.txt`. Two things the build and the tools use are not in the repository and not under MIT:

- `vendor/wch/`: `ch32f20x.h`, `system_ch32f20x.h` (Nanjing Qinheng Microelectronics) and `core_cm3.h` (ARM) from the
  WCH EVT at https://github.com/openwch/ch32f20x, pinned to one commit; `make` downloads them, and they come under
  their authors' terms.
- `vendor/miniware/`: the stock Miniware firmware (`make miniware` downloads it from the Miniware forum) and what
  `make dump` reads off a plate, the Miniware bootloader among it. All rights to them belong to Miniware.
