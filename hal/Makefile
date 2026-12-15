# Makefile for L2 Trigger HAL Library

CC = gcc
CFLAGS = -Wall -fPIC -O2
LDFLAGS = -shared

# Source files
SOURCES = l2trig_hal.c
HEADERS = l2trig_hal.h bits.h

# Output library
TARGET_LIBRARY = libl2trig_hal.so
TARGET = $(TARGET_LIBRARY) l2trig_direct_client

EMULATESMC ?= 0

ifeq ($(EMULATESMC),1)
	SOURCES += smc_emulated.c
else
	SOURCES += smc.c
endif

.PHONY: all clean

all: $(TARGET)

$(TARGET_LIBRARY): $(SOURCES) $(HEADERS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $(TARGET_LIBRARY) $(SOURCES)
	@echo "Built $(TARGET_LIBRARY)"

l2trig_direct_client: l2trig_direct_client.c $(HEADERS) $(TARGET_LIBRARY)
	$(CC) $(CFLAGS) -o $@ $< -L. -ll2trig_hal -Wl,-rpath,.
	@echo "Built l2trig_direct_client"

clean:
	rm -f $(TARGET)
	@echo "Cleaned build artifacts"

