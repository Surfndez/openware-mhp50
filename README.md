# mhp50_fw

Own firmware for the Miniware MHP50 mini hot plate (CH32F208WBU6). The stock firmware is taken apart in
`docs/mhp50.md`; the goal and the owner's decisions are in `docs/SPEC.md`.

Right now the repository holds the skeleton of the firmware: a permanent USB loader and an application with a log and
a crash record. Both show up on USB as 1209:0003; `tools/mhp50.py` talks to them (`info`, `flash`, `log`, `fault`,
memory and W25Q64 reads). The loader is installed once through the stock Miniware DFU disk at 0x08010000; after that
the application (0x08012000) is flashed over USB with `make flash`, without any button.

## Build

Needs `arm-none-eabi-gcc` (`/opt/homebrew/bin`) and Python 3.

```
make loader     # build/loader/mhp50_loader.hex, in the form of the stock Miniware hex
make app        # build/app/mhp50_app.hex
```

## On the plate

The plate is plugged into the bench host (`BENCH_HOST`, default `root@10.31.41.232`); the targets run the tools there
over ssh.

```
make install    # once, plate plugged in with A held: copy the loader onto the MHP50_DFU disk; then replug without buttons
make flash      # build the app and flash it over USB through the loader
make info       # loader or app, build id
make log        # the application log kept in RAM (make log-follow keeps following it)
make fault      # the recorded crash of the application, if any
make dump       # bootloader, option bytes, UID and W25Q64 into vendor/miniware/dump/ (the app must run)
make stock      # plate plugged in with A held: the stock APP V3.02 and UI V2.01 back
```

`make help` lists the targets.
