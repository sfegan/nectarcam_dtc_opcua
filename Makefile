# Top-level Makefile for nectarcam_dtc_opcua project

.PHONY: all build clean help dummy

# Subdirectories to build
SUBDIRS = hal l2tcp_server

all: build

build:
	@echo "Building HAL library$(BUILD_SUFFIX)..."
	@$(MAKE) -C hal
	@echo "Building L2TCP Server..."
	@$(MAKE) -C l2tcp_server

dummy:
	@echo "Building HAL library with EMULATESMC mode..."
	@$(MAKE) -C hal EMULATESMC=1
	@echo "Building L2TCP Server..."
	@$(MAKE) -C l2tcp_server

clean:
	@echo "Cleaning build artifacts..."
	@$(MAKE) -C hal clean
	@$(MAKE) -C l2tcp_server clean
	rm -f l2trig_emulator_state.dat
	rm -rf __pycache__

help:
	@echo "nectarcam_dtc_opcua Build System"
	@echo "=================================="
	@echo ""
	@echo "Targets:"
	@echo "  all         - Build the project (default)"
	@echo "  build       - Build the HAL library, direct client and L2TCP server"
	@echo "  dummy       - Build with the emulated SMC bus, for testing without hardware"
	@echo "  clean       - Clean build artifacts"
	@echo "  help        - Show this help message"
	@echo ""
	@echo "Examples:"
	@echo "  make                    # Build normally"
	@echo "  make dummy              # Build with the emulated SMC bus"
	@echo ""
	@echo "Binaries for the L2CB are cross-compiled by the GitHub Actions"
	@echo "workflow and copied to the board with scp (see README.md)."

.DEFAULT_GOAL := all
