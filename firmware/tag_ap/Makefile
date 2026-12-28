# Native Ubuntu Makefile for TagAP Orchestrator Firmware (no Nix required)
# Builds XIP app-region binaries for flash 0x0000D000 (stock bootloader preserved).

TC32_BIN ?= $(HOME)/.local/opt/tc32/bin
TELINK_SDK ?= $(HOME)/.local/opt/telink_sdk/atc_sdk

CC      := $(TC32_BIN)/tc32-elf-gcc
LD      := $(TC32_BIN)/tc32-elf-ld
OBJCOPY := $(TC32_BIN)/tc32-elf-objcopy
OBJDUMP := $(TC32_BIN)/tc32-elf-objdump
NM      := $(TC32_BIN)/tc32-elf-nm
SIZE    := $(TC32_BIN)/tc32-elf-size

COMP := $(TELINK_SDK)/components
BUILD := build
LINK_LD := link_xip_d000.ld

CFLAGS := -DCHIP_TYPE=CHIP_TYPE_8258 \
          -ffunction-sections -fdata-sections -Wall -O2 \
          -fpack-struct -fshort-enums -finline-small-functions \
          -std=gnu99 -funsigned-char -fshort-wchar -fms-extensions \
          -Wno-unused -I$(COMP) -Isrc

LDFLAGS := --gc-sections -L$(COMP)/proj_lib -T $(LINK_LD)
LIBS    := -llt_8258

SDK_SRCS := \
    $(COMP)/drivers/8258/adc.c \
    $(COMP)/drivers/8258/aes.c \
    $(COMP)/drivers/8258/analog.c \
    $(COMP)/drivers/8258/bsp.c \
    $(COMP)/drivers/8258/clock.c \
    $(COMP)/drivers/8258/flash.c \
    $(COMP)/drivers/8258/gpio_8258.c \
    $(COMP)/drivers/8258/rf_pa.c \
    $(COMP)/drivers/8258/timer.c \
    $(COMP)/drivers/8258/watchdog.c \
    $(COMP)/common/string.c \
    $(COMP)/common/utility.c \
    $(COMP)/vendor/common/blt_common.c

APP_SRCS := \
    src/main.c \
    src/ble_service.c \
    src/rf_engine.c \
    src/epd_ui.c

SDK_OBJS := $(patsubst $(COMP)/%.c,$(BUILD)/sdk/%.o,$(SDK_SRCS))
APP_OBJS := $(patsubst src/%.c,$(BUILD)/app/%.o,$(APP_SRCS))
BOOT_OBJ := $(BUILD)/cstartup_tag_ap.o
DIV_OBJ  := $(BUILD)/div_mod.o

all: $(BUILD)/tag_ap_app.bin $(BUILD)/xip_smoke_app.bin $(BUILD)/sws_flasher.bin

$(BUILD)/cstartup_tag_ap.o: src/cstartup_tag_ap.S
	@mkdir -p $(dir $@)
	$(CC) -c -o $@ $<

$(BUILD)/div_mod.o: $(COMP)/boot/div_mod.S
	@mkdir -p $(dir $@)
	$(CC) -c -o $@ $<

$(BUILD)/sdk/%.o: $(COMP)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

APP_HDRS := $(wildcard src/*.h)

$(BUILD)/app/%.o: src/%.c $(APP_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

# ---- Target 1: Full TagAP Orchestrator Firmware (XIP @ 0xD000) ----
$(BUILD)/tag_ap.elf: $(BOOT_OBJ) $(DIV_OBJ) $(SDK_OBJS) $(APP_OBJS) $(LINK_LD)
	$(LD) $(LDFLAGS) -Map=$(BUILD)/tag_ap.map -o $@ $(BOOT_OBJ) $(DIV_OBJ) $(SDK_OBJS) $(APP_OBJS) $(LIBS)
	$(SIZE) $@

$(BUILD)/tag_ap_raw.bin: $(BUILD)/tag_ap.elf
	$(OBJCOPY) -O binary $< $@

$(BUILD)/tag_ap_app.bin: $(BUILD)/tag_ap_raw.bin $(BUILD)/tag_ap.elf ../../tools/mk_app_image.py
	@ICLOAD=$$($(NM) $(BUILD)/tag_ap.elf | awk '$$3 == "_icload_size_" {print "0x"$$1}'); \
	echo "Stamping XIP boot header (+0x1A = _icload_size_ = $$ICLOAD)"; \
	python3 ../../tools/mk_app_image.py fix $(BUILD)/tag_ap_raw.bin $@ --ramcode-size $$ICLOAD

# ---- Target 2: Minimal XIP Smoke Test (XIP @ 0xD000, zero SDK/BLE) ----
$(BUILD)/xip_smoke.o: src/xip_smoke.c
	@mkdir -p $(dir $@)
	$(CC) -Os -ffunction-sections -fdata-sections -Wall -std=gnu99 -c -o $@ $<

$(BUILD)/xip_smoke.elf: $(BOOT_OBJ) $(BUILD)/xip_smoke.o $(LINK_LD)
	$(LD) --gc-sections -T $(LINK_LD) -Map=$(BUILD)/xip_smoke.map -o $@ $(BOOT_OBJ) $(BUILD)/xip_smoke.o
	$(SIZE) $@

$(BUILD)/xip_smoke_raw.bin: $(BUILD)/xip_smoke.elf
	$(OBJCOPY) -O binary $< $@

$(BUILD)/xip_smoke_app.bin: $(BUILD)/xip_smoke_raw.bin $(BUILD)/xip_smoke.elf ../../tools/mk_app_image.py
	@ICLOAD=$$($(NM) $(BUILD)/xip_smoke.elf | awk '$$3 == "_icload_size_" {print "0x"$$1}'); \
	echo "Stamping XIP smoke boot header (+0x1A = _icload_size_ = $$ICLOAD)"; \
	python3 ../../tools/mk_app_image.py fix $(BUILD)/xip_smoke_raw.bin $@ --ramcode-size $$ICLOAD

# ---- Target 3: RAM-boot SWS-Mailbox SPI Flash Programmer (any size up to 512 KiB) ----
RAM_STARTUP := ram/startup.S
RAM_LINKLD  := ram/link.ld

$(BUILD)/ram_startup.o: $(RAM_STARTUP)
	@mkdir -p $(dir $@)
	$(CC) -c -o $@ $<

$(BUILD)/sws_flasher.o: src/sws_flasher.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

FLASHER_OBJS := $(BUILD)/ram_startup.o $(DIV_OBJ) \
    $(BUILD)/sdk/drivers/8258/analog.o \
    $(BUILD)/sdk/drivers/8258/bsp.o \
    $(BUILD)/sdk/drivers/8258/clock.o \
    $(BUILD)/sdk/drivers/8258/flash.o \
    $(BUILD)/sdk/drivers/8258/gpio_8258.o \
    $(BUILD)/sdk/drivers/8258/timer.o \
    $(BUILD)/sdk/drivers/8258/watchdog.o \
    $(BUILD)/sws_flasher.o

$(BUILD)/sws_flasher.elf: $(FLASHER_OBJS) $(RAM_LINKLD)
	$(LD) --gc-sections -L$(COMP)/proj_lib -T $(RAM_LINKLD) -Map=$(BUILD)/sws_flasher.map -o $@ $(FLASHER_OBJS)
	$(SIZE) $@

$(BUILD)/sws_flasher.bin: $(BUILD)/sws_flasher.elf
	$(OBJCOPY) -O binary $< $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean
