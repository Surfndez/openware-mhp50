# openware-mhp50: the permanent USB loader, the application, and flashing over USB.

# Settings of this checkout, not committed (BENCH_HOST, CROSS).
-include local.mk

CROSS   ?= arm-none-eabi-
CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE    := $(CROSS)size

# The MHP50 sits on USB of this computer, where the tools run; with BENCH_HOST=user@host it sits on that host, and
# the tools are copied there and run over ssh.
BENCH_HOST ?=
SSH        := /usr/bin/ssh -o BatchMode=yes
REMOTE_DIR := mhp50_fw
PY         := $(if $(BENCH_HOST),.venv/bin/python,python3)

# on_bench FILES,COMMAND[,SSH_FLAGS]: run COMMAND where the plate is, after copying FILES there (rsync -R keeps the
# repository layout under REMOTE_DIR).
on_bench = $(if $(BENCH_HOST),rsync -aR -e '$(SSH)' $(1) $(BENCH_HOST):$(REMOTE_DIR)/ && \
    $(SSH) $(3) $(BENCH_HOST) "cd $(REMOTE_DIR) && $(2)",$(2))

# Files of others the build and `make stock` need; they are not in the repository, make downloads them.
# Three CH32F20x headers of the WCH EVT, pinned to one commit of github.com/openwch/ch32f20x.
WCH_URL   := https://raw.githubusercontent.com/openwch/ch32f20x/d54bae0574c23504c31c40f036718d4320962950/EVT/EXAM
WCH_FILES := vendor/wch/ch32f20x.h vendor/wch/core_cm3.h vendor/wch/system_ch32f20x.h
vendor/wch/ch32f20x.h:        URL := $(WCH_URL)/SRC/StdPeriphDriver/inc/ch32f20x.h
vendor/wch/core_cm3.h:        URL := $(WCH_URL)/SRC/CMSIS/core_cm3.h
vendor/wch/system_ch32f20x.h: URL := $(WCH_URL)/ADC/ADC_DMA/system_ch32f20x.h
# The stock firmware as Miniware publishes it on its forum (docs/SPEC.md 2).
MINIWARE_ZIPS := $(addprefix vendor/miniware/,MHP50APPV101.zip MHP50APPV201.zip MHP50APPV302.zip)
$(MINIWARE_ZIPS): URL = https://forum.minidso.com/forumdownload/$(notdir $@)

BUILD := build

# Identifies one build of an image: REQ_INFO reports it back, the vector table carries it.
IMAGE_ID := $(shell date +%s)

# -DCH32F20x_D8W: the CH32F208 variant of the vendor header.
CFLAGS := -mcpu=cortex-m3 -mthumb -Os -Wall -Wextra -ffreestanding -MMD -MP \
          -fno-unwind-tables -fno-asynchronous-unwind-tables \
          -ffunction-sections -fdata-sections \
          -Ifw/common -Ivendor/wch -DCH32F20x_D8W

LOADER_OBJ := $(addprefix $(BUILD)/loader/,startup.o system.o board.o usb.o flash.o main.o)
APP_OBJ    := $(addprefix $(BUILD)/app/,startup.o system.o board.o usb.o log.o spi.o lcd.o fonts.o adc.o module.o \
                fault.o profile.o msc.o disk.o runlog.o string.o ff.o ffunicode.o fan.o led.o buttons.o heater.o \
                regulator.o i2c.o tilt.o pd.o pd_msg.o screen.o chart.o flash.o settings.o main.o)

LOADER_HEX := $(BUILD)/loader/mhp50_loader.hex
APP_HEX    := $(BUILD)/app/mhp50_app.hex

FORCE:

-include $(wildcard $(BUILD)/*/*.d)

.DEFAULT_GOAL := help

.PHONY: help loader app fonts screens pdtest miniware install stock bench-env flash info log log-follow fault press dump clean FORCE

help:
	@echo "make loader     build $(LOADER_HEX): the loader (flash 0x08010000-0x08011FFF), in the form of the stock Miniware hex"
	@echo "make app        build $(APP_HEX): the application (flash 0x08012000-0x08052FFF)"
	@echo "make fonts      regenerate fw/app/fonts.c and fonts.h from vendor/fonts/"
	@echo "make screens    draw the screens with the firmware's own drawing code into $(BUILD)/screens/*.png"
	@echo "make pdtest     build and run the host test of the USB PD message layer (fw/app/pd_msg.c)"
	@echo "make miniware   download the stock Miniware firmware into vendor/miniware/ (make stock fetches the V3.02 zip itself)"
	@echo "make clean      remove build output"
	@echo "BENCH_HOST=user@host runs the targets below on that host over ssh; empty (default): on this computer. Put it in local.mk"
	@echo "make install    copy the loader onto the DFU disk of the plate (plugged in with A held; Linux, root); once"
	@echo "make stock      put the stock APP V3.02 and UI V2.01 back through the same DFU disk"
	@echo "make flash      build the app and flash it over USB through the loader"
	@echo "make info       print what the plate reports over USB (loader or app, build id)"
	@echo "make log        print the application log kept in the plate RAM"
	@echo "make log-follow follow the application log over USB (Ctrl-C to stop)"
	@echo "make fault      print the recorded fault of the application, if any"
	@echo "make dump       read the bootloader, the option bytes, the UID and the W25Q64 into vendor/miniware/dump/ (the app must run)"
	@echo "make press BUTTON=a|b [LONG=1]  press a button of the plate over USB (the app must run)"

loader: $(LOADER_HEX)
	@$(SIZE) $(BUILD)/loader/mhp50_loader.elf

app: $(APP_HEX)
	@$(SIZE) $(BUILD)/app/mhp50_app.elf

# The screen fonts: generated C, committed, so the build needs no font tools.
fonts:
	python3 tools/mkfont.py

# The screens on this computer: fw/app/lcd.c built for the host against the stub panel of tools/screens/, which
# paints the ST7735 stream it writes into a picture of the panel. HOSTCC is the compiler of this computer, not CROSS.
HOSTCC       ?= cc
SCREENS_SRC  := tools/screens/screens.c fw/app/screen.c fw/app/chart.c fw/app/profile.c fw/app/lcd.c fw/app/fonts.c
SCREENS_DIR  := $(BUILD)/screens

screens: $(SCREENS_SRC) tools/screens/ch32f20x.h tools/screens/png.py
	mkdir -p $(SCREENS_DIR)
	$(HOSTCC) -std=c11 -Wall -Wextra -O1 -Itools/screens -Ifw/common -Ifw/app \
	    $(SCREENS_SRC) -o $(SCREENS_DIR)/screens
	$(SCREENS_DIR)/screens $(SCREENS_DIR)
	python3 tools/screens/png.py $(SCREENS_DIR)
	mkdir -p docs/screens
	for f in $(SCREENS_DIR)/*-4x.png; do \
	    case $$f in *big_font*) continue;; esac; \
	    cp $$f docs/screens/$$(basename $$f -4x.png).png; done

# The USB PD message layer on this computer: fw/app/pd_msg.c is pure, so the test builds it with the host compiler.
PDTEST_DIR   := $(BUILD)/pdtest

pdtest: tools/pdtest/pd_msg_test.c fw/app/pd_msg.c fw/app/pd_msg.h
	mkdir -p $(PDTEST_DIR)
	$(HOSTCC) -std=c11 -O1 -Wall -Wextra -Ifw/app tools/pdtest/pd_msg_test.c fw/app/pd_msg.c -o $(PDTEST_DIR)/pd_msg_test
	$(PDTEST_DIR)/pd_msg_test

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

$(BUILD)/$(1)/%.o: fw/$(1)/%.c | $(BUILD)/$(1) $(WCH_FILES)
	$$(CC) $$(CFLAGS) -c $$< -o $$@

$(BUILD)/$(1)/%.o: fw/common/%.c | $(BUILD)/$(1) $(WCH_FILES)
	$$(CC) $$(CFLAGS) -c $$< -o $$@

$(BUILD)/$(1):
	mkdir -p $$@

# The build id is in the vector table: rebuild it on every make.
$(BUILD)/$(1)/startup.o: CFLAGS += -DIMAGE_ID=$(IMAGE_ID)
$(BUILD)/$(1)/startup.o: FORCE
endef
$(eval $(call image_rules,loader,LOADER))
$(eval $(call image_rules,app,APP))

# FatFs as published (vendor/fatfs/), for the application's read-only view of the USB disk. Its configuration is
# fw/app/ffconf.h, and fw/app/string.h stands in for the C library's.
$(BUILD)/app/%.o: CFLAGS += -Ifw/app -Ivendor/fatfs

$(BUILD)/app/%.o: vendor/fatfs/%.c | $(BUILD)/app $(WCH_FILES)
	$(CC) $(CFLAGS) -c $< -o $@

# ---- Downloads -------------------------------------------------------------------

$(WCH_FILES) $(MINIWARE_ZIPS):
	curl -fsSL --create-dirs -o $@.part $(URL) && mv $@.part $@

miniware: $(MINIWARE_ZIPS)

# ---- On the plate ----------------------------------------------------------------

# The stock files, in the order the Miniware readme gives.
STOCK_ZIP := vendor/miniware/MHP50APPV302.zip
STOCK_HEX := MHP50APPV302_Part1.hex MHP50APPV302_Part2.hex MHP50UIV201.hex

install: loader
	$(call on_bench,tools/dfu.sh $(LOADER_HEX),sh tools/dfu.sh $(LOADER_HEX))

stock: $(STOCK_ZIP)
	rm -rf build/stock && mkdir -p build/stock
	unzip -jq $(STOCK_ZIP) $(addprefix MHP50APPV302/,$(STOCK_HEX)) -d build/stock
	for f in $(STOCK_HEX); do $(call on_bench,tools/dfu.sh build/stock/$$f,sh tools/dfu.sh build/stock/$$f) || exit 1; done

# Create the venv with pyusb on BENCH_HOST once; nothing to do on this computer.
bench-env:
	$(if $(BENCH_HOST),$(SSH) $(BENCH_HOST) 'mkdir -p $(REMOTE_DIR) && cd $(REMOTE_DIR) && \
	    { test -x .venv/bin/python || python3 -m venv .venv; } && \
	    { .venv/bin/python -c "import usb.core; usb.core.find()" 2>/dev/null || .venv/bin/pip install pyusb; }')

flash: $(APP_HEX) bench-env
	$(call on_bench,tools/mhp50.py $(APP_HEX),$(PY) tools/mhp50.py flash $(APP_HEX))

info: bench-env
	$(call on_bench,tools/mhp50.py,$(PY) tools/mhp50.py info)

log: bench-env
	$(call on_bench,tools/mhp50.py,$(PY) tools/mhp50.py log)

# ssh -tt: a pty on the host even without a local terminal, so Ctrl-C or a dropped connection ends
# mhp50.py there instead of leaving it polling the plate.
log-follow: bench-env
	$(call on_bench,tools/mhp50.py,$(PY) tools/mhp50.py log -f,-tt)

fault: bench-env
	$(call on_bench,tools/mhp50.py,$(PY) tools/mhp50.py fault)

press: bench-env
	$(call on_bench,tools/mhp50.py,$(PY) tools/mhp50.py press $(BUTTON) $(if $(LONG),--long))

dump: bench-env
	$(call on_bench,tools/mhp50.py,$(PY) tools/mhp50.py dump vendor/miniware/dump)
	$(if $(BENCH_HOST),mkdir -p vendor/miniware/dump && \
	    rsync -a -e '$(SSH)' $(BENCH_HOST):$(REMOTE_DIR)/vendor/miniware/dump/ vendor/miniware/dump/)

clean:
	rm -rf build
