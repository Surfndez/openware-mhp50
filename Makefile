# MHP50 firmware: the permanent USB loader, the application, and flashing over USB.

CROSS   := /opt/homebrew/bin/arm-none-eabi-
CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE    := $(CROSS)size

# The MHP50 sits on USB of this host; tools/mhp50.py runs there.
BENCH_HOST ?= root@10.31.41.232
SSH        := /usr/bin/ssh -o BatchMode=yes
REMOTE_DIR := /root/mhp50_fw

BUILD := build

# Identifies one build of an image: REQ_INFO reports it back, the vector table carries it.
IMAGE_ID := $(shell date +%s)

# -DCH32F20x_D8W: the CH32F208 variant of the vendor header.
CFLAGS := -mcpu=cortex-m3 -mthumb -Os -Wall -Wextra -ffreestanding -MMD -MP \
          -fno-unwind-tables -fno-asynchronous-unwind-tables \
          -ffunction-sections -fdata-sections \
          -Ifw/common -Ivendor/wch -DCH32F20x_D8W

LOADER_OBJ := $(addprefix $(BUILD)/loader/,startup.o system.o board.o usb.o flash.o main.o)
APP_OBJ    := $(addprefix $(BUILD)/app/,startup.o system.o board.o usb.o log.o spi.o fault.o main.o)

LOADER_HEX := $(BUILD)/loader/mhp50_loader.hex
APP_HEX    := $(BUILD)/app/mhp50_app.hex

FORCE:

-include $(wildcard $(BUILD)/*/*.d)

.DEFAULT_GOAL := help

.PHONY: help loader app install stock bench-env flash info log log-follow fault dump clean FORCE

help:
	@echo "make loader     build $(LOADER_HEX): the loader (flash 0x08010000-0x08011FFF), in the form of the stock Miniware hex"
	@echo "make app        build $(APP_HEX): the application (flash 0x08012000-0x08052FFF)"
	@echo "make install    copy the loader onto the DFU disk of the plate (plugged in with A held) through $(BENCH_HOST); once"
	@echo "make stock      put the stock APP V3.02 and UI V2.01 back through the same DFU disk"
	@echo "make flash      build the app and flash it over USB through the loader, through $(BENCH_HOST) (BENCH_HOST=user@host to change)"
	@echo "make info       print what the plate reports over USB (loader or app, build id)"
	@echo "make log        print the application log kept in the plate RAM"
	@echo "make log-follow follow the application log over USB (Ctrl-C to stop)"
	@echo "make fault      print the recorded fault of the application, if any"
	@echo "make dump       read the bootloader, the option bytes, the UID and the W25Q64 into vendor/miniware/dump/ (the app must run)"
	@echo "make clean      remove build output"

loader: $(LOADER_HEX)
	@$(SIZE) $(BUILD)/loader/mhp50_loader.elf

app: $(APP_HEX)
	@$(SIZE) $(BUILD)/app/mhp50_app.elf

# Every image builds its own object files from its own directory and fw/common.
define image_rules
$(BUILD)/$(1)/mhp50_$(1).elf: $$($(2)_OBJ) fw/$(1)/link.ld fw/common/image.ld
	$$(CC) -mcpu=cortex-m3 -mthumb -nostdlib -Wl,-L,fw/common -T fw/$(1)/link.ld \
	    -Wl,--gc-sections -Wl,-Map=$(BUILD)/$(1)/mhp50_$(1).map $$($(2)_OBJ) -lgcc -o $$@

$(BUILD)/$(1)/objcopy.hex: $(BUILD)/$(1)/mhp50_$(1).elf
	$$(OBJCOPY) -O ihex $$< $$@

# tools/mkhex.py re-cuts the objcopy records into 16-byte-aligned rows of 16 bytes, like the stock hex.
$(BUILD)/$(1)/mhp50_$(1).hex: $(BUILD)/$(1)/objcopy.hex tools/mkhex.py
	python3 tools/mkhex.py $$@ $$<

$(BUILD)/$(1)/%.o: fw/$(1)/%.c | $(BUILD)/$(1)
	$$(CC) $$(CFLAGS) -c $$< -o $$@

$(BUILD)/$(1)/%.o: fw/common/%.c | $(BUILD)/$(1)
	$$(CC) $$(CFLAGS) -c $$< -o $$@

$(BUILD)/$(1):
	mkdir -p $$@

# The build id is in the vector table: rebuild it on every make.
$(BUILD)/$(1)/startup.o: CFLAGS += -DIMAGE_ID=$(IMAGE_ID)
$(BUILD)/$(1)/startup.o: FORCE
endef
$(eval $(call image_rules,loader,LOADER))
$(eval $(call image_rules,app,APP))

# ---- Bench host ------------------------------------------------------------------

# The stock files, in the order the Miniware readme gives.
STOCK_ZIP := vendor/miniware/MHP50APPV302.zip
STOCK_HEX := MHP50APPV302_Part1.hex MHP50APPV302_Part2.hex MHP50UIV201.hex

install: loader
	rsync -aR -e '$(SSH)' tools/dfu.sh $(LOADER_HEX) $(BENCH_HOST):$(REMOTE_DIR)/
	$(SSH) $(BENCH_HOST) 'sh $(REMOTE_DIR)/tools/dfu.sh $(REMOTE_DIR)/$(LOADER_HEX)'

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
flash: $(APP_HEX) bench-env
	rsync -aR -e '$(SSH)' tools/mhp50.py $(APP_HEX) $(BENCH_HOST):$(REMOTE_DIR)/
	$(SSH) $(BENCH_HOST) 'cd $(REMOTE_DIR) && .venv/bin/python tools/mhp50.py flash $(APP_HEX)'

info: bench-env
	rsync -aR -e '$(SSH)' tools/mhp50.py $(BENCH_HOST):$(REMOTE_DIR)/
	$(SSH) $(BENCH_HOST) 'cd $(REMOTE_DIR) && .venv/bin/python tools/mhp50.py info'

log: bench-env
	rsync -aR -e '$(SSH)' tools/mhp50.py $(BENCH_HOST):$(REMOTE_DIR)/
	$(SSH) $(BENCH_HOST) 'cd $(REMOTE_DIR) && .venv/bin/python tools/mhp50.py log'

# ssh -tt: a pty on the host even without a local terminal, so Ctrl-C or a dropped connection ends
# mhp50.py there instead of leaving it polling the plate.
log-follow: bench-env
	rsync -aR -e '$(SSH)' tools/mhp50.py $(BENCH_HOST):$(REMOTE_DIR)/
	$(SSH) -tt $(BENCH_HOST) 'cd $(REMOTE_DIR) && .venv/bin/python tools/mhp50.py log -f'

fault: bench-env
	rsync -aR -e '$(SSH)' tools/mhp50.py $(BENCH_HOST):$(REMOTE_DIR)/
	$(SSH) $(BENCH_HOST) 'cd $(REMOTE_DIR) && .venv/bin/python tools/mhp50.py fault'

dump: bench-env
	rsync -aR -e '$(SSH)' tools/mhp50.py $(BENCH_HOST):$(REMOTE_DIR)/
	$(SSH) $(BENCH_HOST) 'cd $(REMOTE_DIR) && .venv/bin/python tools/mhp50.py dump vendor/miniware/dump'
	mkdir -p vendor/miniware/dump
	rsync -a -e '$(SSH)' $(BENCH_HOST):$(REMOTE_DIR)/vendor/miniware/dump/ vendor/miniware/dump/

clean:
	rm -rf build
