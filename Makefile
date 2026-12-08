# Tone Trixter — Daisy Seed3
#
# Build:  make
# Flash:  make program-dfu     (hold BOOT, tap RESET to enter DFU, then run this)
# Watch:  screen /dev/tty.usbmodem* 115200
#
# ⚠ libDaisy must be on the seed3-updates branch, pinned to e1f740a. Seed3 support is NOT on main:
# main's board enum stops at DAISY_SEED_2_DFM and has no TAC5242 entry, so a stock libDaisy would
# configure the wrong codec. See CLAUDE.md.

TARGET = tone_trixter_daisy

# ⚠ BOOT_SRAM, not the default BOOT_NONE. The STM32H750 has only 128 KB of INTERNAL flash and the
# port overflows it: dsp_chain + the FFTConvolver alone are ~40 KB on top of ~100 KB of diagnostics.
# BOOT_SRAM gives 512 KB and runs from fast internal SRAM rather than external QSPI, which matters
# for a convolver.
#
# ⚠ ONE-TIME SETUP: the Daisy bootloader must be installed first --  make program-boot
# After that, `make program-dfu` (or `make flash`) works as before, and startup is slightly slower
# because the bootloader copies the app into SRAM.
APP_TYPE = BOOT_SRAM

C_SOURCES = \
	build_id.c \
	audio/sd_spi.c \
	audio/sd_diskio.c \
	audio/wav_load.c \
	audio/usbd_msc_storage.c \
	audio/usbd_desc_msc.c \
	audio/usbd_audio_in.c \
	audio/usbd_composite.c \
	audio/usbd_desc_composite.c \
	$(LIBDAISY_DIR)/Middlewares/Third_Party/FatFs/src/option/ccsbcs.c \
	$(LIBDAISY_DIR)/Middlewares/ST/STM32_USB_Device_Library/Class/MSC/Src/usbd_msc.c \
	$(LIBDAISY_DIR)/Middlewares/ST/STM32_USB_Device_Library/Class/MSC/Src/usbd_msc_bot.c \
	audio/usbd_msc_scsi_tt.c \
	$(LIBDAISY_DIR)/Middlewares/ST/STM32_USB_Device_Library/Class/MSC/Src/usbd_msc_data.c \
	$(LIBDAISY_DIR)/Middlewares/ST/STM32_USB_Device_Library/Core/Src/usbd_ctlreq.c

# ⚠ USB DRIVE MODE. libDaisy builds only the CDC class; the MSC (mass-storage) class ships in its
# tree unbuilt, so the four class files are pulled in here, with our own storage table and
# descriptors (audio/usbd_msc_storage.c, audio/usbd_desc_msc.c). See audio/usb_msc.h.

# ⚠ libDaisy compiles FatFs but NOT its code-page tables, while its ffconf.h sets _USE_LFN 1 --
# so ff.c references ff_convert/ff_wtoupper and nothing defines them. ccsbcs.c supplies both for
# the single-byte code pages. Without it the link fails the moment long filenames are enabled.

CPP_SOURCES = \
	main.cpp \
	audio/dsp_chain.cpp \
	audio/sd_daisy_shim.cpp \
	audio/tt_store.cpp \
	audio/tuner.cpp \
	audio/menu.cpp \
	audio/oled_shim.cpp \
	audio/backing.cpp \
	audio/recorder.cpp \
	audio/takes.cpp \
	audio/looper.cpp \
	audio/usb_msc.cpp \
	audio/usb_audio.cpp \
	lib/FFTConvolver/FFTConvolver.cpp \
	lib/FFTConvolver/TwoStageFFTConvolver.cpp \
	lib/FFTConvolver/AudioFFT.cpp \
	lib/FFTConvolver/Utilities.cpp

C_INCLUDES += -Iaudio/usbd_override -I. -Ilib/FFTConvolver \
	-I$(LIBDAISY_DIR)/Middlewares/Third_Party/FatFs/src \
	-I$(LIBDAISY_DIR)/Middlewares/ST/STM32_USB_Device_Library/Class/MSC/Inc \
	-I$(LIBDAISY_DIR)/Middlewares/ST/STM32_USB_Device_Library/Class/AUDIO/Inc \
	-I$(LIBDAISY_DIR)/Middlewares/ST/STM32_USB_Device_Library/Class/CDC/Inc

# SDKs live outside the repo, alongside the Pico SDK, so they are never committed here.
# Override on the command line if yours is elsewhere:  make LIBDAISY_DIR=/path/to/libDaisy
LIBDAISY_DIR ?= /Users/dylan/dev/sdk/daisy/libDaisy
DAISYSP_DIR  ?= /Users/dylan/dev/sdk/daisy/DaisySP

# SD DRIVER SWITCH. Default SD_SDMMC=1 = audio/sd_sdmmc.c, the STM32's native SDMMC1 on a 4-bit bus
# (default since 2026-11-27, bench-verified ~6 MB/s). `make SD_SDMMC=0` = the old bit-bang SPI driver (sd_spi.c, ~166 KB/s).
# The Rev A PCB routes all six SD lines to D1..D6 = SDMMC1, and it is ~20-60x faster.
#   SD_SDMMC_DIV=8   slower bus clock (default 4 = 25 MHz; 8 = 12.5 MHz) for bring-up
#   SD_SDMMC_1BIT=1  1-bit bus (DAT0 only) for bring-up
# Pass the same flags to `make program-dfu`. Switching the flag auto-cleans build/ (see the stamp below),
# because main.cpp and the diskio/MSC files compile differently under it.
SD_SDMMC      ?= 1
SD_SDMMC_DIV  ?= 4
SD_SDMMC_1BIT ?= 0
ifeq ($(SD_SDMMC),1)
C_SOURCES := $(filter-out audio/sd_spi.c,$(C_SOURCES)) audio/sd_sdmmc.c
C_DEFS    += -DTT_SD_SDMMC -DTT_SDMMC_CLKDIV=$(SD_SDMMC_DIV) -DTT_SDMMC_1BIT=$(SD_SDMMC_1BIT)
endif
SD_DRIVER_ID := sdmmc=$(SD_SDMMC),div=$(SD_SDMMC_DIV),1bit=$(SD_SDMMC_1BIT)
ifneq ($(shell cat build/.sd_driver 2>/dev/null),$(SD_DRIVER_ID))
$(info SD driver config changed -> $(SD_DRIVER_ID): cleaning build/)
$(shell rm -rf build && mkdir -p build && echo '$(SD_DRIVER_ID)' > build/.sd_driver)
endif

SYSTEM_FILES_DIR = $(LIBDAISY_DIR)/core
include $(SYSTEM_FILES_DIR)/Makefile

# ⚠ FLOAT PRINTF. libDaisy links --specs=nano.specs, and newlib-nano leaves floating-point
# conversion OUT of the printf family unless this symbol is forced in. Without it every "%f" in the
# build prints NOTHING -- silently, with no warning and no link error.
#
# Found 2026-09-06 as "no value on the BK level screen", but the same blank hit every DSP parameter
# value in the menu (menu.cpp:210/219/221), the GR meter number, the tuner's cents readout, and the
# `bklevel` terminal reply. ⚠ It is very likely also the real cause of the earlier "tuner engages
# but shows no note".
#
# ⚠ Appended AFTER the include on purpose: libDaisy sets LDFLAGS there, and the link rule expands
# the variable when it runs, so adding to it here reaches the linker.
LDFLAGS += -u _printf_float

# BUILD ID + ELF ARCHIVE (2026-12-08). build_id.c recompiles on every `make` with a fresh timestamp id,
# read back out of the flashed .bin itself (its "TTBUILD=<id>" string) so the archive name can never
# disagree with the image; the firmware prints it in the banner and the watchdog crash
# report. Every `program-dfu` (so also `flash` / `flash-wait`) first copies the ELF it is about to flash
# to elf_archive/<id>.elf (gitignored), so a crash PC from any past build resolves with
#   arm-none-eabi-addr2line -fe elf_archive/<id>.elf 0x<PC>
BUILD_ID := $(shell date +%Y%m%d-%H%M%S)
.PHONY: FORCE archive-elf
FORCE:
$(BUILD_DIR)/build_id.o: C_DEFS += -DTT_BUILD_ID=\"$(BUILD_ID)\"
$(BUILD_DIR)/build_id.o: FORCE
archive-elf:
	@id=$$(LC_ALL=C grep -aoE 'TTBUILD=[0-9]{8}-[0-9]{6}' $(BUILD_DIR)/$(TARGET).bin 2>/dev/null | head -1 | cut -d= -f2); \
	if [ -n "$$id" ] && [ -f $(BUILD_DIR)/$(TARGET).elf ]; then \
	  mkdir -p elf_archive && cp $(BUILD_DIR)/$(TARGET).elf elf_archive/$$id.elf && echo "archived elf_archive/$$id.elf"; \
	else echo "archive-elf: no build id / ELF -- nothing archived"; fi
program-dfu: archive-elf

# Convenience: build then flash in one step. The board must already be in DFU --
# hold the ENCODER SWITCH for 5 s (see main.cpp), or hold BOOT and tap RESET if
# those buttons are still reachable.
.PHONY: flash
flash: all program-dfu

# Wait for a DFU device to appear, then flash. The Daisy bootloader only opens its DFU window for
# ~2 s at power-up, which is hard to hit by hand -- start this, THEN power-cycle the board.
.PHONY: flash-wait
flash-wait: all
	@echo "Waiting for DFU -- power-cycle the Daisy now (Ctrl-C to give up)..."
	@while ! dfu-util -l 2>/dev/null | grep -qi "0483:df11"; do sleep 0.2; done
	@echo "DFU found, flashing."
	@$(MAKE) program-dfu
