PROJECT_ROOT := ../..
STUBS := stubs
CC ?= cc
TARGET := uzepokey_capture
CFLAGS ?= -O3 -g0
CFLAGS += -std=gnu99 -Wall -Wextra -Werror -ffunction-sections -fdata-sections
CFLAGS += -I$(STUBS) -I$(PROJECT_ROOT)
CFLAGS += -DUZEPOKEY_HAVE_PFF=1 -DUZEPOKEY_ENABLE_CACHE_WRITE=0 -DUZEPOKEY_ENABLE_CAPTURE=1 -DUZEPOKEY_CAPTURE_MAX_EVENTS=255
CFLAGS += -DUZEPOKEY_HOST_CONVERTER=1
UZEPOKEY_MIX_SHIFT ?= 0
CFLAGS += -DUZEPOKEY_MIX_SHIFT=$(UZEPOKEY_MIX_SHIFT)
LDFLAGS += -Wl,--gc-sections

OBJECTS := uzepokey_capture.o UzePOKEY_host.o Emulation_host.o Cache_host.o

.PHONY: all clean check-source-headers
all: check-source-headers $(TARGET)


check-source-headers:
	@grep -q '^#ifndef UZEPOKEY_CACHE_H' $(PROJECT_ROOT)/Cache.h || { \
		echo "ERROR: $(PROJECT_ROOT)/Cache.h is not the UzePOKEY C header (it may have been overwritten by generated database data)."; \
		echo "Restore Cache.h from the project archive before building."; exit 1; \
	}

$(OBJECTS): | check-source-headers

$(TARGET): $(OBJECTS)
	$(CC) $(LDFLAGS) $^ -o $@

uzepokey_capture.o: uzepokey_capture.c $(PROJECT_ROOT)/UzePOKEY.h $(PROJECT_ROOT)/Emulation.h $(PROJECT_ROOT)/Cache.h
	$(CC) $(CFLAGS) -c $< -o $@

UzePOKEY_host.o: $(PROJECT_ROOT)/UzePOKEY.c $(PROJECT_ROOT)/UzePOKEY.h $(PROJECT_ROOT)/Emulation.h $(PROJECT_ROOT)/Cache.h
	$(CC) $(CFLAGS) -Dmain=uzepokey_rom_main -c $< -o $@

Emulation_host.o: $(PROJECT_ROOT)/Emulation.c $(PROJECT_ROOT)/Emulation.h $(PROJECT_ROOT)/Cache.h
	$(CC) $(CFLAGS) -c $< -o $@

Cache_host.o: $(PROJECT_ROOT)/Cache.c $(PROJECT_ROOT)/Cache.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(TARGET) $(OBJECTS)
