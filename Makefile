# MHP50 firmware: the probe image and the tool that reads the plate through it over USB.

CROSS   := /opt/homebrew/bin/arm-none-eabi-
CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE    := $(CROSS)size

# The MHP50 sits on USB of this host; tools/mhp50.py runs there.
BENCH_HOST ?= root@10.31.41.232
SSH        := /usr/bin/ssh -o BatchMode=yes
REMOTE_DIR := /root/mhp50_fw

BUILD := build/probe

# Identifies one build of the probe: REQ_INFO reports it back.
IMAGE_ID := $(shell date +%s)

# -DCH32F20x_D8W: the CH32F208 variant of the vendor header.
CFLAGS := -mcpu=cortex-m3 -mthumb -Os -Wall -Wextra -ffreestanding -MMD -MP \
          -fno-unwind-tables -fno-asynchronous-unwind-tables \
          -ffunction-sections -fdata-sections \
          -Ifw/probe -Ivendor/wch -DCH32F20x_D8W

PROBE_OBJ := $(addprefix $(BUILD)/,startup.o system.o board.o spi.o usb.o main.o)

FORCE:

-include $(wildcard $(BUILD)/*.d)

.DEFAULT_GOAL := help

.PHONY: help probe install stock bench-env info dump clean FORCE

help:
	@echo "make probe   build $(BUILD)/probe.{elf,bin,hex}: the probe image for the Miniware DFU disk (flash 0x08010000-0x08052FFF)"
	@echo "make install copy the probe onto the DFU disk of the plate (plugged in with A held) through $(BENCH_HOST)"
	@echo "make stock   put the stock APP V3.02 and UI V2.01 back through the same DFU disk"
	@echo "make info    print what the probe reports over USB, through $(BENCH_HOST) (BENCH_HOST=user@host to change)"
	@echo "make dump    read the bootloader, the option bytes, the UID and the W25Q64 through the probe into vendor/miniware/dump/"
	@echo "make clean   remove build output"

probe: $(BUILD)/probe.elf $(BUILD)/probe.bin $(BUILD)/probe.hex
	@$(SIZE) $(BUILD)/probe.elf

$(BUILD)/probe.elf: $(PROBE_OBJ) fw/probe/link.ld
	$(CC) -mcpu=cortex-m3 -mthumb -nostdlib -T fw/probe/link.ld \
	    -Wl,--gc-sections -Wl,-Map=$(BUILD)/probe.map $(PROBE_OBJ) -lgcc -o $@

$(BUILD)/probe.bin: $(BUILD)/probe.elf
	$(OBJCOPY) -O binary $< $@

# tools/mkhex.py re-cuts the objcopy records into 16-byte-aligned rows of 16 bytes, like the stock hex.
$(BUILD)/probe.hex: $(BUILD)/objcopy.hex tools/mkhex.py
	python3 tools/mkhex.py $@ $<

$(BUILD)/objcopy.hex: $(BUILD)/probe.elf
	$(OBJCOPY) -O ihex $< $@

$(BUILD)/%.o: fw/probe/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD):
	mkdir -p $@

# The build id changes on every make.
$(BUILD)/main.o: CFLAGS += -DIMAGE_ID=$(IMAGE_ID)
$(BUILD)/main.o: FORCE

# ---- Bench host ------------------------------------------------------------------

# The stock files, in the order the Miniware readme gives.
STOCK_ZIP := vendor/miniware/MHP50APPV302.zip
STOCK_HEX := MHP50APPV302_Part1.hex MHP50APPV302_Part2.hex MHP50UIV201.hex

install: probe
	rsync -aR -e '$(SSH)' tools/dfu.sh $(BUILD)/probe.hex $(BENCH_HOST):$(REMOTE_DIR)/
	$(SSH) $(BENCH_HOST) 'sh $(REMOTE_DIR)/tools/dfu.sh $(REMOTE_DIR)/$(BUILD)/probe.hex'

stock:
	rm -rf build/stock && mkdir -p build/stock
	unzip -jq $(STOCK_ZIP) $(addprefix MHP50APPV302/,$(STOCK_HEX)) -d build/stock
	rsync -aR -e '$(SSH)' tools/dfu.sh build/stock $(BENCH_HOST):$(REMOTE_DIR)/
	for f in $(STOCK_HEX); do $(SSH) $(BENCH_HOST) "sh $(REMOTE_DIR)/tools/dfu.sh $(REMOTE_DIR)/build/stock/$$f" || exit 1; done

# Create the venv with pyusb on the host once.
bench-env:
	$(SSH) $(BENCH_HOST) 'mkdir -p $(REMOTE_DIR) && cd $(REMOTE_DIR) && \
	    { test -x .venv/bin/python || python3 -m venv .venv; } && \
	    { .venv/bin/python -c "import usb.core; usb.core.find()" 2>/dev/null || .venv/bin/pip install pyusb; }'

# rsync -R keeps the repository layout under $(REMOTE_DIR).
info: bench-env
	rsync -aR -e '$(SSH)' tools/mhp50.py $(BENCH_HOST):$(REMOTE_DIR)/
	$(SSH) $(BENCH_HOST) 'cd $(REMOTE_DIR) && .venv/bin/python tools/mhp50.py info'

dump: bench-env
	rsync -aR -e '$(SSH)' tools/mhp50.py $(BENCH_HOST):$(REMOTE_DIR)/
	$(SSH) $(BENCH_HOST) 'cd $(REMOTE_DIR) && .venv/bin/python tools/mhp50.py dump vendor/miniware/dump'
	mkdir -p vendor/miniware/dump
	rsync -a -e '$(SSH)' $(BENCH_HOST):$(REMOTE_DIR)/vendor/miniware/dump/ vendor/miniware/dump/

clean:
	rm -rf build
