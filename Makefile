TARGET   := g106_open
BUILD    := build
PORT     ?= /dev/ttyUSB0

CC       := arm-none-eabi-gcc
OBJCOPY  := arm-none-eabi-objcopy
SIZE     := arm-none-eabi-size

# Official stock firmware, needed at build time: the original UI fonts/icons are extracted from
# it. Not part of this repository: downloaded from the official update archive on first build
# (or put G106Fw-V1.4b01.xgf into stock/ by hand), checked by sha256.
STOCK_URL := https://radioddity.s3.amazonaws.com/2025-07-03_G106_Firmware_update_V1.4.zip
STOCK_SHA := 95bd0b0adea0027cd75855aa280ad97ee8abd17620786a5e6d2c23f8dc01d113
STOCK_XGF := stock/G106Fw-V1.4b01.xgf
STOCK     := stock/G106Fw-V1.4b01.bin
STOCK_TX  := stock/G106Fw-V1.4b01.txall.bin
SRCS     := $(wildcard src/*.c)
OBJS     := $(SRCS:src/%.c=$(BUILD)/%.o) $(BUILD)/stock_gfx.o

ARCH     := -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard
CFLAGS   := $(ARCH) -std=c11 -O2 -ffp-contract=fast -g3 -Wall -Wextra -ffunction-sections -fdata-sections \
            -ffreestanding -MMD -MP
LDFLAGS  := $(ARCH) -T ld/g106_app.ld -nostartfiles --specs=nano.specs --specs=nosys.specs \
            -Wl,--gc-sections -Wl,-Map=$(BUILD)/$(TARGET).map
LDLIBS   := -lm

.PHONY: all clean flash-swd flash-iap restore-stock-swd stock test-cwdec test-nr bench-nr test-cessb test-tx FORCE

all: $(BUILD)/$(TARGET).bin $(BUILD)/$(TARGET).xgf

# __DATE__/__TIME__ (banner, splash, VER) must match the image: always recompile their users.
$(BUILD)/main.o $(BUILD)/radio.o: FORCE
FORCE:

# VERSION screen: last tag (+ commits since it, "+" = uncommitted changes) and the commit.
FW_VERSION := $(shell git describe --tags --dirty=+ 2>/dev/null | sed 's/-g[0-9a-f]*//')
FW_COMMIT  := $(shell git rev-parse --short=7 HEAD 2>/dev/null)
$(BUILD)/radio.o: CFLAGS += -DFW_VERSION='"$(or $(FW_VERSION),dev)"' -DFW_COMMIT='"$(or $(FW_COMMIT),?)"'

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(STOCK): $(STOCK_XGF) tools/xgf.py
	python3 -I tools/xgf.py dec $< $@

# Stock app with the amateur-band TX limit removed (what restore-stock-swd writes).
$(STOCK_TX): $(STOCK) tools/patch_txall.py
	python3 -I tools/patch_txall.py $< $@

stock: $(STOCK) $(STOCK_TX)

$(STOCK_XGF):
	mkdir -p $(@D)
	curl -sSLf -o $(@D)/stock.zip $(STOCK_URL)
	unzip -p $(@D)/stock.zip $(@F) > $@.tmp
	@echo "$(STOCK_SHA)  $@.tmp" | sha256sum -c --quiet || { rm -f $@.tmp; echo "unexpected $(@F)"; exit 1; }
	mv $@.tmp $@
	rm -f $(@D)/stock.zip

# Original UI fonts/icons, extracted from the stock image at build time (not in src/).
$(BUILD)/stock_gfx.c: $(STOCK) tools/extract_stock_gfx.py | $(BUILD)
	python3 -I tools/extract_stock_gfx.py $(STOCK) $@

$(BUILD)/stock_gfx.o: $(BUILD)/stock_gfx.c src/gfx_data.h
	$(CC) $(CFLAGS) -Isrc -c $< -o $@

$(BUILD)/$(TARGET).elf: $(OBJS) ld/g106_app.ld
	$(CC) $(LDFLAGS) $(OBJS) $(LDLIBS) -o $@
	$(SIZE) $@

$(BUILD)/$(TARGET).bin: $(BUILD)/$(TARGET).elf
	$(OBJCOPY) -O binary $< $@

$(BUILD)/$(TARGET).xgf: $(BUILD)/$(TARGET).bin
	python3 -I tools/xgf.py enc $< $@

$(BUILD):
	mkdir -p $@

# Halts the CPU (no reset!), writes the app from 0x08020000, then powers the radio off via PC7.
flash-swd: $(BUILD)/$(TARGET).bin
	tools/flash_swd.sh $<

# Stock-bootloader IAP over USART1 (builds first). Radio already in the IAP menu: flashes at once;
# otherwise power it on holding the volume button. Note: IAP sets RDP1 again (SWD then unusable).
flash-iap: $(BUILD)/$(TARGET).xgf
	@if fuser $(PORT) >/dev/null 2>&1; then echo "$(PORT) is busy (close the terminal/script using it)"; exit 1; fi
	python3 -I tools/flash_iap.py $(PORT) $<

restore-stock-swd: $(STOCK_TX)
	tools/flash_swd.sh $<

# Host test of the CW decoder (simulated receiver tap, see tools/cwdec_test.c); SEED=n varies the noise.
HOSTCC ?= cc
test-cwdec: | $(BUILD)
	$(HOSTCC) -O2 -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Isrc tools/cwdec_test.c src/cwdec.c -lm -o $(BUILD)/cwdec_test
	$(BUILD)/cwdec_test

# Host test of the receive noise reduction (SNR gain, distortion, musical noise, tracking, stability).
test-nr: | $(BUILD)
	$(HOSTCC) -O2 -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Isrc tools/nr_test.c src/nr.c -lm -o $(BUILD)/nr_test
	$(BUILD)/nr_test $(SEED)

# Host test of the controlled envelope SSB stage (envelope peak, power gain, spectrum, delay).
test-cessb: | $(BUILD)
	$(HOSTCC) -O2 -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Isrc tools/cessb_test.c src/cessb.c -lm -o $(BUILD)/cessb_test
	$(BUILD)/cessb_test

# Host test of the S-meter level (src/spectrum.c): carriers, noise, neighbours, calibration.
test-smeter: | $(BUILD)
	$(HOSTCC) -O2 -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Isrc tools/smeter_test.c src/spectrum.c -lm -o $(BUILD)/smeter_test
	$(BUILD)/smeter_test

# The real SSB voice TX chain of src/audio.c (mic -> I/Q), M4 build under qemu-arm.
test-tx: | $(BUILD)
	$(CC) $(ARCH) -std=c11 -O2 -ffp-contract=fast -ffreestanding -Isrc tools/tx_test.c src/cessb.c src/nr.c \
	    -nostartfiles --specs=nano.specs --specs=nosys.specs -lm -Wl,-Ttext-segment=0x100000 \
	    -Wl,--unresolved-symbols=ignore-all -o $(BUILD)/tx_test.elf
	qemu-arm -cpu max $(BUILD)/tx_test.elf

# Cortex-M4 cycle estimate of the noise reduction: M4 build of src/nr.c traced under qemu-arm.
bench-nr: | $(BUILD)
	$(CC) $(ARCH) -std=c11 -O2 -ffp-contract=fast -ffreestanding -Isrc tools/nr_bench.c src/nr.c \
	    -nostartfiles --specs=nano.specs --specs=nosys.specs -lm -Wl,-Ttext-segment=0x100000 -o $(BUILD)/nr_bench.elf
	qemu-arm -cpu max -one-insn-per-tb -d exec,nochain -D $(BUILD)/nr_bench.log $(BUILD)/nr_bench.elf
	python3 -I tools/nr_cycles.py $(BUILD)/nr_bench.elf $(BUILD)/nr_bench.log
	rm -f $(BUILD)/nr_bench.log

clean:
	rm -rf $(BUILD)

-include $(OBJS:.o=.d)
