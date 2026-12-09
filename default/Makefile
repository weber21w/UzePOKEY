.DEFAULT_GOAL := all

RAM_LIMIT ?= 4096
STACK_RESERVE ?= 512
PROJECT = UzePOKEY
MCU = atmega644
TARGET = $(PROJECT).elf
CC = avr-gcc
INFO = ../gameinfo.properties
UZEBIN_DIR = ../../../bin
KERNEL_DIR = ../../../kernel
FLASH_LIMIT = 61440

KERNEL_OPTIONS = -DVIDEO_MODE=3 -DINTRO_LOGO=0 -DTILE_WIDTH=8 -DSCREEN_TILES_V=15 -DFIRST_RENDER_LINE=68
KERNEL_OPTIONS += -DMAX_SPRITES=1 -DRAM_TILES_COUNT=4 -DRESOLUTION_EXT=1 -DVRAM_TILES_H=32
KERNEL_OPTIONS += -DUART=0 -DUART_RX_BUFFER_SIZE=32 -DUART_TX_BUFFER_SIZE=8 -DINCLUDE_DEFAULT_WAVES=0
KERNEL_OPTIONS += -DNO_EEPROM_FORMAT=1 -DNO_CHANNELS=1
KERNEL_OPTIONS += -DSOUND_MIXER=0 -DENABLE_MIXER=0 -DCONTROLLERS_VSYNC_READ=0 -DTRANSLUCENT_COLOR=0xC7
KERNEL_OPTIONS += -DPF_USE_LSEEK=1 -DPF_USE_DIR=1 -DPF_USE_WRITE=1 -D_PF_USE_WRITE=1 -D_FS_USE_WRITE=1 -DSPIRAM_DETECT_SIZE=1

DEMO_OPTIONS = -DUZEPOKEY_CACHE_OFFSET=61952UL -DUZEPOKEY_ROM_FILENAME=\"UZEPOKEY.UZE\"
DEMO_OPTIONS += -DUZEPOKEY_ENABLE_ILLEGAL_OPS=0

COMMON = -mmcu=$(MCU)
CFLAGS = $(COMMON) -Wall -Wextra -gdwarf-2 -std=gnu99 -DF_CPU=28636360UL -Os -fsigned-char
CFLAGS += -ffunction-sections -fdata-sections -flto -mcall-prologues -ffreestanding -fomit-frame-pointer
CFLAGS += $(KERNEL_OPTIONS) $(DEMO_OPTIONS) -MD -MP -MT $(*F).o -MF dep/$(@F).d
ASMFLAGS = $(COMMON) $(CFLAGS) -x assembler-with-cpp -Wa,-gdwarf2
LDFLAGS = $(COMMON) -Wl,-Map=$(PROJECT).map,-gc-sections,--relax -flto
HEX_FLASH_FLAGS = -R .eeprom
HEX_EEPROM_FLAGS = -j .eeprom --set-section-flags=.eeprom="alloc,load" --change-section-lma .eeprom=0 --no-change-warnings

OBJECTS = uzeboxVideoEngineCore.o uzeboxCore.o uzeboxVideoEngine.o pff.o diskio.o spiram.o \
 UzePOKEY.o Pokey.o Pokey6502.o Sap.o PokeyCache.o soundMixerCustom.o
INCLUDES = -I"$(KERNEL_DIR)" -I".."
RESOURCES = ../data/tiles.inc
CACHE_TOOL_DIR = ../cache-tool
CACHE_FILE = $(CACHE_TOOL_DIR)/UzePOKEY.cache
CACHE_MANIFEST = $(CACHE_TOOL_DIR)/UzePOKEY.cache.manifest
PREBUILT_HEADER = ../db-tool/prebuilt_saps.inc
CACHE_MAKER = $(CACHE_TOOL_DIR)/make_cache.py
CACHE_SAP_DIR = ../db-tool/saps
CACHE_LEGACY_SAP_DIR = $(CACHE_TOOL_DIR)/saps
CACHE_SAP_ARGS = --sap-dir $(CACHE_SAP_DIR) --sap-dir $(CACHE_LEGACY_SAP_DIR)
CACHE_HOST_DIR = $(CACHE_TOOL_DIR)/host-converter
CACHE_HOST_CONVERTER = $(CACHE_HOST_DIR)/uzepokey_capture
UZEPOKEY_TARGET_SPI_KIB ?= 128
PACK_INFO = .gameinfo.pack.properties

all: cache $(RESOURCES) $(TARGET) $(PROJECT).hex $(PROJECT).eep $(PROJECT).lss $(PROJECT).uze size check-size check-ram

.PHONY: cache cache-rebuild cache-status host-converter
cache: $(CACHE_HOST_CONVERTER)
	python3 $(CACHE_MAKER) $(CACHE_FILE) --size-mib 8 $(CACHE_SAP_ARGS) --converter $(CACHE_HOST_CONVERTER) --target-spi-kib $(UZEPOKEY_TARGET_SPI_KIB) --manifest $(CACHE_MANIFEST) --prebuilt-header $(PREBUILT_HEADER)

cache-status:
	@count=`find $(CACHE_SAP_DIR) $(CACHE_LEGACY_SAP_DIR) -type f -iname '*.sap' 2>/dev/null | wc -l`; \
	echo "UzePOKEY cache: $$count SAP source file(s) in $(CACHE_SAP_DIR) + legacy $(CACHE_LEGACY_SAP_DIR)"; \
	if [ -f $(CACHE_FILE) ]; then python3 $(CACHE_MAKER) $(CACHE_FILE) --status-only; else echo "UzePOKEY cache file does not exist yet."; fi

cache-rebuild:
	@rm -f $(CACHE_FILE) $(CACHE_MANIFEST) $(PREBUILT_HEADER)
	@$(MAKE) --no-print-directory cache

host-converter: $(CACHE_HOST_CONVERTER)

$(CACHE_HOST_CONVERTER): $(CACHE_HOST_DIR)/uzepokey_capture.c $(CACHE_HOST_DIR)/Makefile ../Sap.c ../Sap.h ../Pokey6502.c ../Pokey6502.h
	$(MAKE) -C $(CACHE_HOST_DIR)


../data/tiles.inc: ../data/tiles.png ../data/tiles.xml
	$(UZEBIN_DIR)/gconvert ../data/tiles.xml

uzeboxVideoEngineCore.o: $(KERNEL_DIR)/uzeboxVideoEngineCore.s Makefile
	$(CC) $(INCLUDES) $(ASMFLAGS) -c $< -o $@
uzeboxCore.o: $(KERNEL_DIR)/uzeboxCore.c Makefile
	$(CC) $(INCLUDES) $(CFLAGS) -c $< -o $@
uzeboxVideoEngine.o: $(KERNEL_DIR)/uzeboxVideoEngine.c Makefile
	$(CC) $(INCLUDES) $(CFLAGS) -c $< -o $@
pff.o: $(KERNEL_DIR)/petitfatfs/pff.c Makefile
	$(CC) $(INCLUDES) $(CFLAGS) -c $< -o $@
diskio.o: $(KERNEL_DIR)/petitfatfs/diskio.c Makefile
	$(CC) $(INCLUDES) $(CFLAGS) -c $< -o $@
spiram.o: $(KERNEL_DIR)/spiram.s Makefile
	$(CC) $(INCLUDES) $(ASMFLAGS) -c $< -o $@
soundMixerCustom.o: ../soundMixerCustom.s Makefile
	$(CC) $(INCLUDES) $(ASMFLAGS) -c $< -o $@

$(PREBUILT_HEADER): | cache
	@test -f $@

UzePOKEY.o: ../UzePOKEY.c ../UzePOKEY.h $(PREBUILT_HEADER) Makefile | cache
	$(CC) $(INCLUDES) $(CFLAGS) -c $< -o $@
Pokey.o: ../Pokey.c ../Pokey.h Makefile
	$(CC) $(INCLUDES) $(CFLAGS) -c $< -o $@
Pokey6502.o: ../Pokey6502.c ../Pokey6502.h Makefile
	$(CC) $(INCLUDES) $(CFLAGS) -c $< -o $@
Sap.o: ../Sap.c ../Sap.h Makefile
	$(CC) $(INCLUDES) $(CFLAGS) -c $< -o $@
PokeyCache.o: ../PokeyCache.c ../PokeyCache.h Makefile
	$(CC) $(INCLUDES) $(CFLAGS) -c $< -o $@

$(TARGET): $(OBJECTS)
	$(CC) $(LDFLAGS) $(OBJECTS) -o $@

%.hex: $(TARGET)
	avr-objcopy -O ihex $(HEX_FLASH_FLAGS) $< $@
%.eep: $(TARGET)
	-avr-objcopy $(HEX_EEPROM_FLAGS) -O ihex $< $@ || exit 0
%.lss: $(TARGET)
	avr-objdump -h -S $< > $@

$(PACK_INFO): $(INFO) Makefile
	@sed '/^dependency=/d' $(INFO) > $@
	@printf 'dependency=%s\n' '$(CACHE_FILE)' >> $@

%.uze: %.hex $(TARGET) $(PACK_INFO) cache
	$(UZEBIN_DIR)/packrom $(PROJECT).hex $@ $(PACK_INFO)

.PHONY: size check-size check-ram clean clean-host-converter
size: $(TARGET)
	@avr-size -C --mcu=$(MCU) $(TARGET)
check-size: $(TARGET)
	@used=`avr-size -C --mcu=$(MCU) $(TARGET) | awk '/Program:/ {print $$2}'`; test "$$used" -le "$(FLASH_LIMIT)" || { echo "ERROR: flash $$used > $(FLASH_LIMIT)"; exit 1; }
check-ram: $(TARGET)
	@used=`avr-size -C --mcu=$(MCU) $(TARGET) | awk '/Data:/ {print $$2}'`; lim=`expr $(RAM_LIMIT) - $(STACK_RESERVE)`; test "$$used" -le "$$lim" || { echo "ERROR: static RAM $$used leaves < $(STACK_RESERVE) stack"; exit 1; }
clean-host-converter:
	$(MAKE) -C $(CACHE_HOST_DIR) clean

clean:
	-rm -rf $(OBJECTS) $(TARGET) $(PROJECT).hex $(PROJECT).eep $(PROJECT).lss $(PROJECT).map $(PROJECT).uze dep/* .gameinfo.pack.properties $(CACHE_FILE) $(CACHE_MANIFEST) $(PREBUILT_HEADER)

-include $(shell mkdir -p dep 2>/dev/null) $(wildcard dep/*)
