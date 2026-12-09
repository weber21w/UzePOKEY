PROJECT_ROOT := ../..
STUBS := stubs
CC ?= cc
TARGET := uzepokey_capture
CFLAGS ?= -O3 -g0
CFLAGS += -std=gnu99 -Wall -Wextra -Werror -ffunction-sections -fdata-sections
CFLAGS += -I$(STUBS) -I$(PROJECT_ROOT) -DUZEPOKEY_HOST_CONVERTER=1
LDFLAGS += -Wl,--gc-sections
OBJECTS := uzepokey_capture.o Sap_host.o Pokey6502_host.o

.PHONY: all clean
all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(LDFLAGS) $^ -o $@

uzepokey_capture.o: uzepokey_capture.c $(PROJECT_ROOT)/Sap.h
	$(CC) $(CFLAGS) -c $< -o $@
Sap_host.o: $(PROJECT_ROOT)/Sap.c $(PROJECT_ROOT)/Sap.h $(PROJECT_ROOT)/Pokey6502.h
	$(CC) $(CFLAGS) -c $< -o $@
Pokey6502_host.o: $(PROJECT_ROOT)/Pokey6502.c $(PROJECT_ROOT)/Pokey6502.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(TARGET) $(OBJECTS)
