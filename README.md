<p align="center"><img src="docs/logo.svg" alt="OpenWare" width="480"></p>

# openware-mhp50

Open firmware for the Miniware MHP50 mini hot plate (CH32F208WBU6). The stock firmware is taken apart in
`docs/mhp50.md`; the goal and the owner's decisions are in `docs/SPEC.md`.

OpenWare is a project to rewrite the bad firmware of Miniware's excellent hardware. Its other firmware:
[openware-ts1c](https://github.com/vvzvlad/openware-ts1c) for the TS1C cordless soldering station and its iron.

Right now the repository holds a permanent USB loader and an application. It identifies the module in the socket (the
plates by their 1-Wire EEPROM, the iron adapters by PA3) and reads the temperatures by the stock formulas. Any module
works in one of two modes: a constant temperature set with the buttons (A and B, 5 °C a press), or a G-code profile
picked from the files on the plate's USB disk; a long A changes the mode, a long B starts and stops. A profile walks
the setpoint by time and drives the fan (`M200`, never below the stock curve), the RGB LED (`M150`) and the buzzer
(`K150`). The plates heat in both modes with the stock's heater and regulator, from the DC jack only (8 V or more);
the iron adapters do not heat yet. The stock's protections stop the heating: no plate (the thermocouple open, or the
heater resistance outside 2–7 Ω), the plate tilted over 30°, the module body above 80 °C, the input below 8 V (or a
dip below 4.5 V); the stock's time limit in constant temperature is left out on purpose, it heats until stopped. To
the computer the application is the stock USB disk `MHP50_APP` (the same volume in the plate's external flash), where
the profiles go. It keeps a crash record and writes what the screen shows into a log, and the log of the last run also
lands on that disk as `RUNLOG.TXT`, written as the run goes, so a computer plugged in afterwards sees what happened.
Both show up on USB as 1209:0003; `tools/mhp50.py` talks to them (`info`, `flash`, `log`, `fault`, `press`, `ls`,
`get`, `put` and `format` for the files on the disk, memory and W25Q64 reads). The loader is installed once through
the stock Miniware DFU disk at 0x08010000; after that the application (0x08012000) is flashed over USB with
`make flash`, without any button.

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
