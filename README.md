# mhp50_fw

Own firmware for the Miniware MHP50 mini hot plate (CH32F208WBU6). The stock firmware is taken apart in
`docs/mhp50.md`; the goal and the owner's decisions are in `docs/SPEC.md`.

Right now the repository holds the probe: a small image the stock Miniware bootloader installs from its DFU disk at
0x08010000. It beeps once on start and shows up on USB as 1209:0003; `tools/mhp50.py` reads memory and the external
W25Q64 flash through it.

## Build

Needs `arm-none-eabi-gcc` (`/opt/homebrew/bin`) and Python 3.

```
make probe      # build/probe/probe.hex, in the form of the stock Miniware hex
```

## On the plate

The plate is plugged into the bench host (`BENCH_HOST`, default `root@10.31.41.232`); the targets run the tools there
over ssh.

```
make install    # plate plugged in with A held: copy the probe onto the MHP50_DFU disk; then replug without buttons
make info       # what the running probe reports
make dump       # bootloader, option bytes, UID and W25Q64 into vendor/miniware/dump/
make stock      # plate plugged in with A held: the stock APP V3.02 and UI V2.01 back
```

`make help` lists the targets.
