<p align="center"><img src="docs/logo.svg" alt="OpenWare" width="480"></p>

# openware-mhp50

Русская версия — [README.ru.md](README.ru.md)

Open firmware for the Miniware MHP50 mini hot plate (CH32F208WBU6). Written from scratch; how the stock firmware
and the hardware work is in [docs/mhp50.md](docs/mhp50.md) (in Russian), and what this firmware is for is in
[docs/SPEC.md](docs/SPEC.md).

[OpenWare](https://openware-project.github.io/) is a project to rewrite the bad firmware of Miniware's excellent
hardware. Its other firmware: [openware-ts1c](https://github.com/openware-project/openware-ts1c) for the TS1C
cordless soldering station and its iron.

**Status: early.** It runs on the author's plate. Use it at your own risk ([LICENSE](LICENSE)). The stock firmware
can always be put back: the Miniware updater sits in a part of the flash this firmware never writes.

## How it differs from the stock firmware

| | Stock (APP V3.02) | This firmware |
|---|---|---|
| Reflow | One built-in profile with six numbers: rise, keep, weld, then cooling to 40 °C. A phase ends when the plate is above its target, and nothing times out | Up to sixteen profiles, text files with the extension `.gcode` on the plate's own USB disk. Each is a list of steps with their own times, tolerances and settle times, and it drives the fan, the RGB LED and the buzzer along the way. A step that cannot reach its target gives up and says which one it was |
| Constant temperature | Three presets, and `TIME OVER` cuts the heating `HotOvrTim` minutes after the start (20 by default); pressing the buttons does not reset that count | Four presets, each editable on the plate, or a setpoint set with the buttons 5 °C at a press. No time limit: it heats until it is stopped |
| USB-C | Asks for a fixed PD profile up to 28 V; the input is chosen once, at the start, so a DC plug put in later is not noticed | Takes the most powerful fixed profile up to 20 V, the ceiling of ordinary PD, and heats inside the power of the contract, which a setting can cap further. EPR, where a charger goes above 20 V, is left out on purpose: 100 W is already more than the 90 W the DC jack is set to. Outside a run the input is chosen afresh every second, so a DC plug put in later is taken without a restart |
| The USB disk | The computer always has the volume | The computer sees a medium only in the disk mode, entered from the settings for as long as it takes to copy a file; outside it the volume belongs to the plate, so the two never write it at once |
| What a run leaves behind | Nothing | `RUNLOG.TXT` on that disk, written as the run goes: the plate, the setpoint and how hard it is heating, second by second, with the commands of the profile where they fire |
| Updates | Only through the Miniware DFU disk, holding a button while plugging in | A loader of its own at 0x08010000: the application is flashed over USB with no buttons at all (`tools/mhp50.py flash`), and the loader itself is rewritten by the running application (`tools/mhp50.py flash-loader`), so the DFU disk is needed exactly once, to install the loader. The Miniware bootloader is never written |
| Looking inside | A Bluetooth service for the settings | A log of everything the plate did, the screen among it, read over USB (`tools/mhp50.py log`), a record of the last crash, and a debug build that broadcasts the same log over Bluetooth while the USB-C socket is busy with a charger |
| Phone | A Bluetooth service (since V3.02) that reads and writes the settings and starts the heating | [A page in the phone's browser](#phone-app) over Bluetooth: the plate's temperature, setpoint and power, start and stop, the presets, the settings, and the profiles on its disk, edited as cards or as text with their plan drawn and run from there |
| Tilt | Always on | Can be switched off, for the times when a plate that is not level is the point |
| Source | Closed | MIT, and the interface can be tried in a browser before anything is flashed |

The protections are the stock's own and they stop a run the same way: no plate (the thermocouple open, or the heater
resistance outside 2–7 Ω), the plate tilted over 30°, the module body above 80 °C, the input below 8 V or a dip
below 4.5 V. The plates heat with the stock's heater and regulator, from the DC jack (8 V or more) or from a USB-PD
charger. The iron adapters (SA80, SA115, SA210, SA245) heat to a constant temperature of up to 400 °C with a regulator of
their own, and stop the run if the tip's resistance leaves 2–7 Ω, its sensor opens or shorts, or its reading stops
rising with the heat. **That path has never run on an adapter**: the author has none, so it is written from the stock
firmware's own numbers and checked by arithmetic against them. Plug an adapter in at your own risk, watch the first
run, and tell us what it did.

## Try the interface without a plate

[The emulator](https://openware-project.github.io/openware-mhp50/emulator/) is this firmware itself, built for WebAssembly
and put inside a drawing of the plate: the screen is drawn by the same C that drives the panel, the two buttons at
the sides are the real ones, and the plate, its sensors and the power supply are a model, so nothing gets hot. It is
one file, `docs/emulator/index.html`, which opens from a disk as well: `make emulator` builds it with emscripten.

## Phone app

[The app](https://openware-project.github.io/openware-mhp50/app/) is a web page that talks to the plate over Web
Bluetooth: Chrome on Android, or on an iPhone a browser that has Web Bluetooth, such as Bluefy (not tested). Its first
page is the plate's temperature, setpoint and power with the words of its screen, plus and minus, the presets and
start/stop; swiping shows the run's plan against the temperature and the power with the USB-PD contract. The
profiles on the plate's disk open in an editor that shows each line as a card (ramp, hold, wait, fan, LED, beep) and
the whole as text, draws the plan as it is edited and points at the lines the plate would refuse; from there they
are saved back and run. A `.gcode` file on the phone goes onto the plate's disk with Import, and Export in the editor
saves a profile to the phone. `?demo=idle` at the end of the address (or `heat`, `prog`, `end` for a plate caught in
the middle of something; the screen before connecting links to all four) runs it against a made-up plate, and
`make web` serves it from a checkout on http://localhost:8000.

The plate takes the same text commands over Bluetooth and over USB, in the shape of SCPI: `*IDN?`, `MEAS?`,
`TEMP 180`, `HEAT ON`, `MMEM:CAT?`... The list, with the answers and the errors, is in
[fw/app/scpi.h](fw/app/scpi.h).

## The screen

The two buttons have nothing written on them, so the screen says what they do: an icon at each edge for a tap and
another under it for a hold, with a Morse dot or dash beneath each one. Three rules cover every screen - a tap
moves, a hold on the left opens what is selected and goes back, a hold on the right does what the selected row is
for: it starts and stops the heating, opens the settings, opens a value for editing and enters the disk mode.

Home is the list: its first row is heating by hand, the rows under it are the profiles on the disk, and the last
one is the settings - backlight, buzzer, the power limit of the DC jack, a thermocouple offset, a limit for
USB-PD, where 0 means the whole power of the contract, and the tilt sensor, which can be turned off when a plate
that is not level is the point. They live in a flash page of their own, outside the image that is flashed, so
they survive both a restart and a firmware update. The last row of
the settings is not a value but the way into the disk mode.

The row of heating by hand opens a list of its own: four presets, a row that sets the temperature with the buttons,
and a row that opens the four presets for editing. A hold on the right there heats to the preset the list stands on.

<img src="docs/screens/list_home.png" width="320">

A running profile draws what it planned against what the plate is doing - the dotted curve is the plan, whole from
the first second, and the solid line is the measurement over it - with the temperature as the one big number, the
watts the plate takes and the watts the input allows beside it, and what the run is doing at the bottom.

<img src="docs/screens/program_run.png" width="320">

Every screen is in `docs/UI.md`, and the pictures there are drawn by the firmware's own drawing code on a computer
(`make screens`), so they are what the glass shows, not mock-ups.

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

## Install

Download the `mhp50_full_N.hex` files from the [releases](https://github.com/openware-project/openware-mhp50/releases):
together they are the loader and the application, and they go onto a plate that still has the stock firmware. There
are several of them, like Miniware's own Part1 and Part2, because the stock bootloader has to write each file before
its watchdog runs out.

1. Unplug the plate. Holding button **A**, plug its USB-C into a computer: a disk `MHP50_DFU` appears.
2. Copy `mhp50_full_1.hex` onto it. The disk comes back with the file renamed `mhp50_full_1.rdy`.
3. Copy `mhp50_full_2.hex` the same way and wait for `mhp50_full_2.rdy`; so on for every file, in the order of their
   numbers.
4. Unplug the plate and plug it in again, without holding anything.

If a file comes back as `.err` instead, copy it once more and leave the `.err` file where it is. If the disk holds a
`.hex` file that never became `.rdy`, delete it first: the bootloader writes the first `.hex` it finds there.

Copying:

- macOS: drag the file onto the disk in the Finder. On the TS1C a copy made with `cp` in the Terminal did not go
  through; on this plate that is not tested.
- Linux: `sudo mount -t msdos /dev/sdX /mnt && sudo cp mhp50_full_1.hex /mnt/ && sync && sudo umount /mnt`, with the
  disk's device for `sdX`; wait for the disk to come back, then the same with `mhp50_full_2.hex`, and so on. From a
  checkout, `make install` builds the same files and does this with `tools/dfu.sh`.
- Windows: not tested.

## Update

The plate is a USB serial port (1209:0003), in the loader and in the application alike. The loader takes a new
application over it, with no buttons and without the DFU disk (Python 3 with `pyserial`):

```sh
python3 tools/mhp50.py flash mhp50_app.hex
python3 tools/mhp50.py info        # which image runs, and its build id
python3 tools/mhp50.py flash-loader mhp50_loader.hex   # a new loader, written by the running application
```

From a checkout the same things are `make flash` and `make flash-loader`. On Linux the port is `/dev/ttyACM*`, which
needs root or the `dialout` group; on macOS it is `/dev/cu.usbmodem*` (not tested).

## Back to the stock firmware

Download Miniware's [MHP50APPV302.zip](https://forum.minidso.com/forumdownload/MHP50APPV302.zip) (from the
[Miniware forum](https://forum.minidso.com/forum.php?mod=viewthread&tid=5652)) and copy its hex files onto the
`MHP50_DFU` disk the way "Install" describes, holding **A** while plugging the plate in. From a checkout, `make
stock` fetches them and does it. The stock bootloader, the option bytes, the chip UID and the external flash are
never written by this firmware, so the plate goes back to where it was.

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

The targets run the tools on this computer, which then needs Python 3 with `pyserial`, or over ssh on `BENCH_HOST`
when it is set: `rsync` and `ssh` here, Python 3 there, and the targets put `pyserial` into a venv on that host
themselves.
`make stock` needs `unzip`. `make install` and `make stock` mount the DFU disk with `tools/dfu.sh`, which needs Linux
and root; elsewhere copy the hex onto the `MHP50_DFU` disk by hand.

```
make install    # once, plate plugged in with A held: copy the loader and the application onto the MHP50_DFU disk, file by file; then replug without buttons
make flash      # build the app and flash it over USB through the loader
make flash-loader   # build the loader and write it over USB through the running app
make info       # loader or app, build id
make log        # the application log kept in RAM (make log-follow keeps following it)
make fault      # the recorded crash of the application, if any
make press BUTTON=a LONG=1   # press a button of the plate over USB, here a long A
make dump       # bootloader, option bytes, UID and W25Q64 into vendor/miniware/dump/ (the app must run)
make stock      # plate plugged in with A held: the stock APP V3.02 and UI V2.01 back
```

`make help` lists the targets.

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
