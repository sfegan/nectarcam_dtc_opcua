# L2 Trigger System OPC UA Server

OPC UA server for the NectarCAM L2 Trigger System, providing standardized remote access to the L2CB controller board and CTDB trigger modules.

Copyright 2026, Stephen Fegan <sfegan@llr.in2p3.fr>  
Laboratoire Leprince-Ringuet, CNRS/IN2P3, Ecole Polytechnique, Institut Polytechnique de Paris

---

## Overview

The L2 Trigger System manages 270 trigger modules across 18 crate slots (15 channels per slot). The system uses a split architecture:

1.  **Backend Server (`l2tcp_server`):** A lightweight C-based server running directly on the ARM-based controller board. It manages the low-level SPI hardware interface, implements power ramping, and provides a binary TCP messaging interface for remote control. See [**`PROTOCOL.md`**](PROTOCOL.md) for details on the binary communication protocol.
2.  **OPC UA Bridge (`l2trig_asyncua_bridge.py`):** A Python-based server that runs on a control PC. It connects to the backend server over TCP and exposes the system state and control methods via the OPC UA protocol.
3.  **Direct Client (`l2trig_direct_client`):** A native C command-line tool for the ARM board, used for low-level pre-configuration and diagnostics.
4.  **GUI (`l2trig_gui.py`):** A GUI test application for monitoring and controlling the system via OPC UA.
5.  **TUI (`l2trig_tui.py`):** A terminal-based interactive interface for real-time monitoring and control via OPC UA.

---

## Deployment and Setup

### 1. Obtain ARM Binaries
For the embedded ARM-based controller board, you can download pre-compiled static binaries from the [**GitHub Releases**](https://github.com/sfegan/nectarcam_dtc_opcua/releases) page. Alternatively you can cross-compile from source using the toolchain provided in the `toolchain` directory (only on Linux). The repository contains two applications that can run on the ARM board:
*   `l2tcp_server`: The backend TCP bridge, should be run from a terminal or from `systemd` after boot.
*   `l2trig_direct_client`: The configuration application, can be used interactively or with scripts to pre-configure the system before starting the backend server.

To download the latest release with `wget`:
```bash
wget https://github.com/sfegan/nectarcam_dtc_opcua/releases/download/latest/l2tcp_server
wget https://github.com/sfegan/nectarcam_dtc_opcua/releases/download/latest/l2trig_direct_client
```

The software targets L2CB firmware 032 or later (user manual v17), which adds the clock source selection, L1A back-loop, L1A / BUSY sequence and BUSY timeout. The backend server and the OPC UA bridge must be updated together: they use protocol version 8 and refuse to talk to a different version.

### 2. Install Python Bridge (Control PC)
On your control workstation, you can install the required Python dependencies either using standard `pip` or by creating a dedicated Conda environment. Python 3.11 or later is required (the `asyncua` 2.x OPC UA library depends on it).

#### Option A: Using standard pip
```bash
pip install -r requirements.txt
```

#### Option B: Using Conda (Recommended for Linux)
For a clean environment on a Linux machine, it is recommended to use Conda. If you do not have Conda installed, see the [**instructions at the bottom of this document**](#installing-conda-on-linux).

Once Conda is available, create the environment and install the dependencies:
```bash
conda create -n l2trig python=3.11 -y
conda activate l2trig
pip install -r requirements.txt
```

### 3. Start the Backend Server (ARM Board)
Transfer the `l2tcp_server` binary to the ARM board (via `scp`) and run it:
```bash
./l2tcp_server -p 4242 -v
```

**Available Options:**
- `-p <port>` — TCP listening port (default: 4242)
- `-d <ms>` — Power ramp delay in milliseconds between channels (default: 100ms)
- `-s <device>` — SMC device path (default: `/dev/smcbus0`); the server exits with an error if the device cannot be opened
- `-v` — Verbose logging (repeat for more verbosity)
- `-c <ms>` — Client inactivity timeout in milliseconds (default: 15000ms)
- `-r <ms>` — Socket receive timeout in milliseconds (default: 10ms)
- `-t <ms>` — Socket send timeout in milliseconds (default: 1000ms); a client that stops reading replies is disconnected after this time, so it cannot block the server or a power ramp in progress

### 4. Start the OPC UA Bridge (Control PC)
```bash
python3 l2trig_asyncua_bridge.py --device-host <ARM_BOARD_IP>
```
The bridge will connect to the ARM board and start an OPC UA server on `opc.tcp://0.0.0.0:4840/l2trig/`.

**Note:** By default, channels S21C11-S21C15 are marked as immutable (the server will not modify their state). This can be changed with the `--immutable-channels` option.

### 5. Use the GUI or OPC UA Client if desired
```bash
python3 l2trig_gui.py --server opc.tcp://<CONTROL_PC_IP>:4840/l2trig/
```

---

## Pre-Configuring Hardware

The **Direct Client** (`l2trig_direct_client`) provides native access to the hardware on the ARM board. Use it **before** starting the backend server.

| Command | Description |
| :--- | :--- |
| `l2cb_fw` | Get L2CB firmware revision |
| `ts` | Get L2CB timestamp |
| `state` | Get L2CB control state (MCF, Glitch, TIB block, clock source, L1A back-loop, L1A/BUSY sequence, BUSY timeout) |
| `stat` | Read and decode the L2CB status register (clock / PLL / PPS state, TIB busy stuck, BUSY timeout error) |
| `clocksrc <tib\|local>` | Set clock and PPS source: TIB (normal) or local oscillator (test mode; CTDB clock/PPS outputs are muted for about 1 s on a change) |
| `backloop <on\|off>` | Set L1A back-loop from trigger-up (test mode, bypasses the TIB) |
| `busyseq <on\|off>` | Set L1A / FEB-BUSY sequence |
| `busytimeout [us]` | Get/Set BUSY timeout (1µs steps, 0-255) |
| `clearbusyto` | Clear the latched BUSY timeout error |
| `tib_count` | Get TIB camera input and event output counts |
| `tib_reset` | Reset both TIB hardware counters simultaneously |
| `busy_mask [m]` | Get/Set 32-bit busy mask (hex) |
| `busy_slot <s> <o>`| Set busy mask for specific slot |
| `busy_stuck` | Get 32-bit busy stuck status |
| `mcf <on\|off>` | Enable/Disable MCF propagation |
| `mcfthr [val]` | Get/Set MCF threshold (L1 counts) |
| `mcfdel [val]` | Get/Set MCF delay (20ns steps, 0-7, v14+) |
| `glitch <on\|off>` | Enable/Disable busy glitch filter |
| `tibblock <on\|off>` | Enable/Disable TIB trigger busy block |
| `deadtime [val]` | Get/Set L1 deadtime (5ns steps, 0-255) |
| `l1scalers_start` | Start L1 scaler counters on all CTDB boards |
| `l1scalers_stop` | Stop L1 scaler counters on all CTDB boards |
| `l1scalers <slot> [ch]` | Read L1 scaler counters for one slot; channel 0 is L1A, channels 1-15 are module L1 counters |
| `alll1scalers` | Read L1 scaler counters for all configured slots |
| `trigmask <slot> [m]` | Get/Set trigger mask (16-bit hex) |
| `trig <slot> <ch> [o]`| Get/Set trigger for specific channel |
| `alltrig [on\|off]` | Set all or show matrix of trigger masks |
| `delay <slot> <ch> [v]`| Get/Set trigger delay (32.64ps steps, 0-151) |
| `alldelay [val]` | Set all or show matrix of trigger delays |
| `reg <addr> [val]` | Read or write L2CB register |
| `regscan [all]` | Scan and print L2CB named (or all) registers |
| `sreg <slot> <addr> [v]` | Read or write slave (CTDB) register |
| `sregscan <slot> [all]` | Scan and print named (or all) CTDB slave registers from one slot|
| `allsregscan [all]` | Scan and print named (or all) CTDB slave registers from all slots |
| `ctdb_fw <slot>` | Get CTDB firmware revision |
| `powermask <slot> [m]`| Get/Set power mask (16-bit hex) |
| `power <s> <c> [o]`| Get/Set power for specific channel |
| `allpower [on\|off]` | Set all or show matrix of power channels |
| `cur <slot> <ch>` | Get channel current (code and mA) |
| `under <slot>` | Get under-current error mask |
| `over <slot>` | Get over-current error mask |
| `curmax <slot> [val]`| Get/Set max current limit for slot |
| `allcurmax [val]` | Set all or show vector of max current limits |
| `curmin <slot> [val]`| Get/Set min current limit for slot |
| `allcurmin [val]` | Set all or show vector of min current limits |

The client can be used interactively, allowing commands to be typed from the terminal, or via a script to allow commands to be piped or read from a file. For example, the following will pre-configure the system parameters for the muon candidate flag and disable the trigger from the unused channels in slot 21:

```bash
l2trig_direct_client << 'EOF'
allpower off    # Should presumably be the default on DTC start-up
mcf on          # Enable the muon candidate flag
mcfthr 20       # Set the muon threshold to 20 modules
mcfdel 4        # Set the muon delay to 80 ns (4 × 20ns = 80ns)
trig 21 11 off  # Disable trigger on Slot 21 Channel 11
trig 21 12 off  # Alternatively, disable all five channels with: 
trig 21 13 off  # trigmask 21 0x07FE
trig 21 14 off
trig 21 15 off
EOF
```

---

## OPC UA Interface Reference

### Status Variables (`Monitoring/`)

All monitoring data is accessible under `L2Trigger.Monitoring`:

**Bridge and Connection Status (Scalars):**
- `device_host` (`String`) — Host or IP of the TCP bridge server
- `device_port` (`UInt16`) — Port of the TCP bridge server
- `device_state` (`Int32`) — Device state: 0 if TCP connection down, 1 if TCP connected but no modules powered, 2 if TCP connected and at least one module is powered
- `device_connected` (`Boolean`) — TCP connection state (True if connected)
- `device_connection_uptime` (`Double`) — Time in ms the TCP connection has been up
- `device_connection_downtime` (`Double`) — Time in ms the TCP connection has been down
- `device_polling_interval` (`Double`) — Polling interval in milliseconds

**L2CB Controller Status (Scalars):**
- `CrateFirmwareRevision` (`UInt16`) — Firmware version
- `CrateUpTime` (`UInt64`) — Time since boot (nanoseconds)
- `CrateTIBCameraInputCount` (`UInt32`) — 32-bit hardware counter of camera input triggers (wraps at 2³²)
- `CrateTIBEventOutputCount` (`UInt32`) — 32-bit hardware counter of fanned-out triggers (L1A) (wraps at 2³²)
- `CrateTIBCameraInputRate` (`Double`) — Input rate (Hz), smoothed with a ~2s time constant; counter wrap-around is handled
- `CrateTIBEventOutputRate` (`Double`) — Output rate (Hz), smoothed with a ~2s time constant; counter wrap-around is handled
- `CrateNumMutableModules` (`UInt16`) — Total actively controlled modules
- `CrateNumPoweredModules` (`UInt16`) — Modules currently powered
- `CrateNumTriggerEnabledModules` (`UInt16`) — Modules with trigger enabled
- `CrateNumBoardL1AScalerEnabled` (`UInt16`) — CTDB boards with L1 scalers enabled
- `SystemL1ScalerPollingEnabled` (`Boolean`) — True while the bridge is polling L1/L1A scaler counts

**L2CB Trigger Configuration (Scalars):**
- `CrateMCFEnabled` (`Boolean`) — MCF propagation state
- `CrateBusyGlitchFilterEnabled` (`Boolean`) — Glitch filter state
- `CrateTIBTriggerBusyBlockEnabled` (`Boolean`) — TIB blocking state
- `CrateMCFThreshold` (`UInt16`) — MCF threshold (0-511 modules)
- `CrateMCFDelay` (`Double`) — MCF delay in ns (0-140ns in 20ns steps)
- `CrateL1Deadtime` (`Double`) — L1 deadtime in ns (0-1275ns in 5ns steps)

**L2CB Clock, L1A and BUSY Timeout (Scalars; L2CB firmware 032+):**

Settings:
- `CrateClockSourceLocal` (`Boolean`) — Requested clock/PPS source: local oscillator (test mode) if true, TIB if false
- `CrateL1ABackloopEnabled` (`Boolean`) — L1A back-loop from trigger-up (test mode)
- `CrateL1ABusySequenceEnabled` (`Boolean`) — L1A / FEB-BUSY sequence enabled
- `CrateBusyTimeout` (`Double`) — BUSY timeout in µs (0-255µs in 1µs steps)

Status (from the L2CB status register, refreshed with the fast poll):
- `CrateStatusRegister` (`UInt16`) — Raw status register
- `CrateActiveClockSourceLocal` (`Boolean`) — Clock source actually in use is the local oscillator. Lags `CrateClockSourceLocal` by about 1 s after a change
- `CrateTIBClockLocked` (`Boolean`) — TIB clock PLL locked
- `CrateClockOutputsRunning` (`Boolean`) — Clock outputs to the CTDBs running (false while muted during a clock source change)
- `CrateClockPPSAligned` (`Boolean`) — Clock aligned to PPS
- `CratePPSPhaseError` (`Boolean`) — PPS phase error detected (sticky in hardware)
- `CrateClockLockLost` (`Boolean`) — Clock lock lost for more than 200ms
- `CrateTIBBusyStuck` (`Boolean`) — TIB BUSY stuck
- `CrateBusyTimeoutError` (`Boolean`) — BUSY timeout occurred (latched until cleared with `ClearBusyTimeoutError`)

**Per-Slot Board Data (Arrays; one element per configured slot):**
- `BoardSlotId` (`UInt16[]`) — List of active slot numbers
- `BoardFirmwareRevision` (`UInt16[]`) — Firmware per CTDB board
- `BoardBusyEnabled` (`Boolean[]`) — BUSY enablement status per board
- `BoardBusyStuckStatus` (`Boolean[]`) — BUSY stuck status per board
- `BoardBaseCurrent` (`Double[]`) — Total current per CTDB board (mA in 0.485mA steps)
- `BoardCurrentLimitMin/Max` (`Double[]`) — Current safety limits per CTDB board (mA in 0.485mA steps)
- `BoardL1AScalerCount` (`UInt32[]`) — L1A scaler count per CTDB board
- `BoardL1AScalerEnabled` (`Boolean[]`) — L1 scaler counting state per CTDB board

**Per-Module Data (Arrays; one element per configured channel):**
- `ModulePowerEnabled` (`Boolean[]`) — Power state (1=on/0=off)
- `ModuleCurrent` (`Double[]`) — Current reading (mA in 0.485mA steps)
- `ModuleState` (`String[]`) — Detailed state (on/off/error_over_current/error_under_current/error_both/offline). `offline` means no data is available for the module's board: either the TCP connection is down, or the board's readout is failing (e.g. SPI timeouts), in which case the backend server omits that board while the rest of the crate continues to be monitored
- `ModuleTriggerEnabled` (`Boolean[]`) — Trigger state (1=enabled/0=disabled)
- `ModuleTriggerDelay` (`Double[]`) — Trigger delay in ns (0-4.93ns in 32.64ps steps)
- `ModuleIsMutable` (`Boolean[]`) — Whether server controls this module
- `ModuleSlotId` (`UInt16[]`) — Crate slot ID for this module
- `ModuleChannelId` (`UInt16[]`) — Crate channel ID for this module
- `ModuleL1ScalerCount` (`UInt32[]`) — L1 scaler count per module, flattened in module order
- `ModuleL1ScalerEnabled` (`Boolean[]`) — L1 scaler counting state per module, flattened in module order

**Module Numbering:**
Modules are numbered consecutively starting from 1, ordered by slot and channel. For example, with all slots enabled:
- Modules 1-15: Slot 1, Channels 1-15
- Modules 16-30: Slot 2, Channels 1-15
- ...
- Modules 256-270: Slot 21, Channels 1-15

If only specific slots are enabled (via `--slots`), module numbers are renumbered consecutively across only those slots. The variables `ModuleSlotId` and `ModuleChannelId` can be used to map module indices to their physical slot and channel.

### Control Methods

Methods return a string prefixed with **`OK`** or **`ERROR:`**, including when the backend server reports a hardware error or the TCP connection is lost. Slot arguments take the physical slot number (1-9, 13-21); board arguments take the board index (1 to the number of enabled slots, in slot order); modules are indexed 1-270 (or 1-N if fewer slots are enabled). Physical values (delays, currents, deadtime) are rounded to the nearest hardware step and clipped to the valid range; if a value is clipped, a note is appended to the `OK` result.

| Method | Parameters | Description |
| :--- | :--- | :--- |
| `EmergencyShutdown` | None | Immediately disable all power |
| `ResetTIBEventCount` | None | Reset both hardware TIB counters (camera input and event output) |
| `SetAllBusyEnabled` | `enabled: Boolean` | Enable/Disable BUSY for all active slots |
| `SetBoardBusyEnabled` | `board: Int32, enabled: Boolean` | Enable/Disable BUSY for specific board index |
| `SetSlotBusyEnabled` | `slot: Int16, enabled: Boolean` | Enable/Disable BUSY for specific slot ID |
| `SetAllPowerEnabled` | `enabled: Boolean` | Ramp all modules on/off |
| `SetModulePowerEnabled` | `module: Int32, enabled: Boolean` | Control single module power |
| `SetSlotChannelPowerEnabled` | `slot: Int16, channel: Int16, enabled: Boolean` | Control single module power by slot and channel |
| `SetBoardCurrentLimits` | `board: Int32, min_ma: Double, max_ma: Double` | Configure board current limits (0-1986mA in 0.485mA steps) |
| `SetSlotCurrentLimits` | `slot: Int16, min_ma: Double, max_ma: Double` | Configure board current limits by slot ID (0-1986mA in 0.485mA steps) |
| `SetAllTriggerEnabled` | `enabled: Boolean` | Enable/Disable triggers from all modules |
| `SetModuleTriggerEnabled`| `module: Int32, enabled: Boolean`| Enable/Disable trigger from specific module |
| `SetSlotChannelTriggerEnabled`| `slot: Int16, channel: Int16, enabled: Boolean`| Enable/Disable trigger from specific module by slot and channel |
| `SetAllTriggerDelay` | `delay_ns: Double` | Set uniform trigger delay for all modules (0-4.93ns in 32.64ps steps) |
| `SetModuleTriggerDelay` | `module: Int32, ns: Double` | Set trigger delay for specific module (0-4.93ns in 32.64ps steps) |
| `SetSlotChannelTriggerDelay` | `slot: Int16, channel: Int16, ns: Double` | Set trigger delay for specific module by slot and channel (0-4.93ns in 32.64ps steps) |
| `SetMCFEnabled` | `enabled: Boolean` | Enable muon candidate flag propagation to TIB |
| `SetMCFDelay` | `delay: Double` | Set MCF delay in ns (0-140ns in 20ns steps) |
| `SetMCFThreshold` | `threshold: Int16` | Set MCF threshold in modules (0-511) |
| `SetBusyGlitchFilterEnabled`| `enabled: Boolean` | Enable/Disable busy glitch filter |
| `SetTIBTriggerBusyBlockEnabled`| `enabled: Boolean` | Enable/Disable TIB trigger blocking |
| `SetL1Deadtime` | `deadtime: Double` | Set L1 deadtime in ns (0-1275ns in 5ns steps) |
| `SetClockSourceLocal` | `local: Boolean` | Select the clock/PPS source: local oscillator (true, **test mode**) or TIB (false). CTDB clock/PPS outputs are muted for about 1s during the change |
| `SetL1ABackloopEnabled` | `enabled: Boolean` | Enable/Disable the L1A back-loop from trigger-up (**test mode**, bypasses the TIB) |
| `SetL1ABusySequenceEnabled` | `enabled: Boolean` | Enable/Disable the L1A / FEB-BUSY sequence |
| `SetBusyTimeout` | `timeout_us: Double` | Set BUSY timeout in µs (0-255µs in 1µs steps) |
| `ClearBusyTimeoutError` | None | Clear the latched BUSY timeout error |
| `SetL1ScalerEnabled` | `enabled: Boolean` | Start/stop L1 scaler counters on all active boards |
| `SetModuleIsImmutable` | `module: Int32, immutable: Boolean` | Set whether a module is immutable (protected from changes) |
| `SetSlotChannelIsImmutable` | `slot: Int16, channel: Int16, immutable: Boolean` | Set whether a module is immutable by slot and channel |

---

## Bridge Configuration
The `l2trig_asyncua_bridge.py` supports several advanced options:
- `--device-host`: Host or IP address of the backend TCP server (default: 127.0.0.1)
- `--device-port`: TCP port of the backend server (default: 4242)
- `--device-timeout`: TCP connection and receive timeout in seconds (default: 5.0)
- `--poll-interval`: Frequency of fast updates in seconds for currents and errors (default: 1.0)
- `--poll-ratio`: Ratio of fast to slow polling cycles for firmware and configuration (default: 10, meaning slow poll every 10 fast polls)
- `--variable-lifetime`: Time in seconds for which variables keep an "uncertain, last usable value" status after the TCP connection is lost, before becoming "bad, no communication" (default: 10.0). If the connection is up but the server rejects a poll (fast, slow or L1 scaler counts), the variables from that poll keep their last value and timestamp with "uncertain, last usable value" status, becoming "bad, device failure" once this time has passed since the last successful poll
- `--slots`: Comma-separated list of slots to enable (e.g., `--slots 1,2,3,13,14`); if omitted, all valid slots (1-9, 13-21) are enabled. The bridge refuses to start if any slot is invalid; duplicates are ignored
- `--immutable-channels`: Comma-separated list of channels the server should not modify (default: `S21C11,S21C12,S21C13,S21C14,S21C15`). Format: `S<slot>C<channel>` (e.g., `S1C1,S18C15`)
- `--opcua-endpoint`: OPC UA server endpoint URL (default: `opc.tcp://0.0.0.0:4840/l2trig/`)
- `--opcua-namespace`: OPC UA namespace URI (default: `http://cta-observatory.org/nectarcam/l2trig/`)
- `--opcua-root`: Root object path in the OPC UA address space (default: `L2Trigger`); dot-separated components create nested browse levels
- `--monitoring-path`: Name of the monitoring object under the root (default: `Monitoring`)
- `--opcua-user`: Username:password for authentication (format: `user:pass`). Optional: if omitted (the default), the server accepts anonymous connections. If given, anonymous connections are refused and only this username and password are accepted. Note that the server does not configure an encrypted security policy, so the password is sent unencrypted; use it only on a trusted network.
- `--reconnection-backoff-interval`: Maximum delay between reconnection attempts in seconds (default: 30.0)
- `--log-level`: Logging verbosity (DEBUG, INFO, WARNING, ERROR; default: INFO)
- `--log-file`: Optional path to write logs to file

---

## System Architecture

### Flowchart of software components

```mermaid
graph TD
    subgraph UserLayer ["<b><font size='4'>User Layer (Control PC)</font></b>"]
        direction TB
        User(("👤 User"))
        GUI["GUI Client<br/>(l2trig_gui.py)"]
        TUI["TUI Client<br/>(l2trig_tui.py)"]
        OPC_CLI["OPC UA Test Client CLI<br/>(l2trig_test_opcua_cli.py)"]
        TCP_CLI["TCP Test Client CLI<br/>(l2trig_test_tcp_cli.py)"]
        
        %% Internal links
        User --- GUI
        User --- TUI
        User --- OPC_CLI
        User --- TCP_CLI
    end

    subgraph ControlLayer ["<b><font size='4'>Control Layer</font></b>"]
        Bridge["OPC UA Bridge<br/>(l2trig_asyncua_bridge.py)"]
    end

    subgraph EmbeddedLayer ["<b><font size='4'>Embedded Layer (ARM Board)</font></b>"]
        direction TB
        Backend["Backend TCP Server<br/>(l2tcp_server_main.c)"]
        DirectCLI["Direct CLI Tool<br/>(l2trig_direct_client.c)"]
        HAL[["L2 Trigger HAL (Static Library)<br/>(l2trig_hal.c / smc.c)"]]
        
        %% Internal links
        Backend ---|Function Calls| HAL
        DirectCLI ---|Function Calls| HAL
    end

    subgraph HardwareLayer ["<b><font size='4'>Hardware Layer</font></b>"]
        L2CB["L2CB FPGA"]
        CTDB["CTDB (x18)"]
        
        %% Internal links
        L2CB ---|SPI| CTDB
    end

    %% Cross-layer links
    User -.-|SSH| DirectCLI
    GUI ---|OPC UA| Bridge
    TUI ---|OPC UA| Bridge
    OPC_CLI ---|OPC UA| Bridge
    Bridge ---|TCP/IP| Backend
    TCP_CLI ---|TCP/IP| Backend
    HAL ---|Shared Registers| L2CB

    %% Styling
    style UserLayer fill:#f5f5f5,stroke:#333,stroke-width:2px
    style ControlLayer fill:#e1f5fe,stroke:#01579b,stroke-width:2px
    style EmbeddedLayer fill:#e8f5e9,stroke:#2e7d32,stroke-width:2px
    style HardwareLayer fill:#fff3e0,stroke:#e65100,stroke-width:2px
    
    style User fill:#ffffff,stroke:#333,stroke-width:2px
    style HAL fill:#ffffff,stroke:#333,stroke-width:2px
```

### Layer Descriptions

- **User Layer**: High-level clients for monitoring and control.
- **Control Layer**: The bridge between the standard OPC UA protocol and the custom backend TCP protocol.
- **Embedded Layer**: Software running directly on the ARM-based controller board.
- **Hardware Layer**: The physical L2CB and CTDB hardware components.

### Client Applications

Five client applications are included in the repository for different use cases. Four of them are implemented in Python and run on the control PC, while the `l2trig_direct_client` is a native C application that runs on the ARM board for direct hardware access. Of the four Python applications, three are OPC UA clients that connect to the `l2trig_asyncua_bridge.py` server, while the fourth is a TCP client that connects directly to the `l2tcp_server` backend for low-level testing.

- `l2trig_gui.py`: A GUI application for monitoring and controlling the system via OPC UA. It provides real-time status updates and interactive controls for power and trigger settings. The status panel summarises the clock and L1A / BUSY state, and the "Clock & BUSY" tab beside the crate controls shows the clock, PPS and BUSY status indicators and sets the clock source, L1A back-loop, L1A / BUSY sequence and BUSY timeout. Turning on either test mode (local clock, L1A back-loop) asks for confirmation.
- `l2trig_tui.py`: A text-based terminal interface (TUI) for monitoring and control via OPC UA. It provides a dense, real-time overview of the system state and is ideal for use over remote terminal connections. The fourth header line shows the clock, L1A and BUSY timeout state; keys `G/g` (local clock, test mode), `A/a` (L1A back-loop, test mode) and `S/s` (L1A / BUSY sequence) turn these on/off, `U/u` and `V/v` change the BUSY timeout by ±1µs and ±10µs, and `Z` clears the BUSY timeout error.
- `l2trig_test_opcua_cli.py`: An interactive command-line client for testing and debugging the OPC UA interface. It allows users to read monitoring variables and call control methods directly from the terminal, making it useful for quick tests and automation scripts.
- `l2trig_test_tcp_cli.py`: A simple TCP client for testing the backend server's binary protocol. It can be used to send raw commands and receive responses, bypassing the OPC UA layer for low-level diagnostics.
- `l2trig_direct_client`: A command-line tool that runs on the ARM board, allowing direct access to the hardware for pre-configuration and diagnostics. It supports commands for reading firmware versions, configuring power and trigger settings, and more.

### Active slots vs immutable channels
The backend server can be configured to manage a subset of the total 18 available slots using the `--slots` option of `l2trig_asyncua_bridge` (see [Bridge Configuration](#bridge-configuration)). Only channels in these active slots will be monitored and controlled by the server. This allows for scenarios where not all slots are populated or where CTDB slots are malfunctioning and should be ignored. In this case the backend server will not attempt communication with inactive slots, with two exceptions: `EmergencyShutdown` switches off power in all 18 slots, and starting or stopping the L1 scalers (`SetL1ScalerEnabled`) is a broadcast write received by all boards. Active slots can only be changed by restarting the OPCUA server with a different `--slots` configuration. The list of active slots is communicated to the backend server at startup of the OPCUA server - the backend server itself does not need to be restarted when the active slots are changed. The variables `BoardSlotId` and `ModuleSlotId` can be used to map the module indices to their physical slot numbers.

Immutable channels are a separate concept that applies to individual channels within the active slots. An immutable channel is one whose power or trigger state the backend server will not change, with the exception of `EmergencyShutdown`, which switches off power to every channel, immutable or not. This allows users to protect specific channels from being powered on or off by the server, which can be useful for known faulty modules or for safety reasons. By default, channels S21C11-S21C15 are marked as immutable, since they are not connected to FEB modules by default, but this can be customized with the `--immutable-channels` option. The list of immutable channels can be modified on the fly by calling the `SetModuleIsImmutable` or `SetSlotChannelIsImmutable` methods via OPCUA, which can be used to add or remove immutability from specific channels without restarting the server OPCUA or backend server. The OPCUA server maintains the list of immutable channels in memory and communicates it to the backend server, enforcing it when processing power and trigger control requests (and in particular, when processing the `SetAllPowerEnabled` request).

### Safe Power Ramping
The backend server implements a **round-robin sequence** to prevent excessive inrush currents. When `SetAllPowerEnabled(true)` is called:
1.  The server automatically recovers any channels in an under/over current error state by un-powering them before proceeding.
2.  The first module in each CTDB board is powered up (S1C1, S2C1, S9C1, S13C1... S21C1).
3.  A configurable delay (default 100ms) is introduced to allow inrush currents to stabilize.
4.  The sequence moves to the next module attached to each CTDB board (S1C2, ... S21C2) and these two steps repeat until all modules are powered.
5.  The power state of any immutable channels is not changed by the ramp.

### Recovery from Under/Overcurrent Errors
If a module is in an under/over current error state, the backend server **automatically clears this error** when the channel is commanded to power on, either using `SetModulePowerEnabled(True)` or during the `SetAllPowerEnabled(True)` ramp sequence. Any such channel is turned off before attempting to power it on again. 

The user does not need to manually clear errors by calling `SetModulePowerEnabled(False)` explicitly before calling `SetModulePowerEnabled(True)`.

If a module is consistently tripped due to a hardware fault, the server will log this and continue to attempt to power it on during each ramp sequence. The user can choose to disable the channel permanently by marking it as immutable (e.g., `--immutable-channels S1C5,S2C3`), which will prevent the server from attempting to change its state.

---

## Cross-compilation of Backend Server Using Supplied Toolchain
The `toolchain` directory contains a prebuilt crosstool-ng GCC cross-compiler (`arm-926ejs-linux-gnueabi`, targeting the ARMv5TE ARM926EJ-S processor on the controller board), packaged as a tarball that runs on x86-64 Linux. To build the binaries (as implemented in the GitHub actions workflow included here), run the following command from the repository root:

```bash
tar -xzf toolchain/crosstoll-ng-1.2.00-arm-926ejs-linux-gnueabi.tar.gz -C toolchain
PATH=$PWD/toolchain/arm-926ejs-linux-gnueabi/bin:$PATH
cd l2tcp_server
arm-926ejs-linux-gnueabi-gcc -std=gnu99 -march=armv5te -I../hal -static -o l2tcp_server l2tcp_server_main.c ../hal/smc.c ../hal/l2trig_hal.c
```

---

## Installing Conda on Linux
If you do not have Conda installed on your Linux machine, you can install Miniconda with the following commands:

```bash
mkdir -p ~/miniconda3
wget https://repo.anaconda.com/miniconda/Miniconda3-latest-Linux-x86_64.sh -O ~/miniconda3/miniconda.sh
bash ~/miniconda3/miniconda.sh -b -u -p ~/miniconda3
rm -rf ~/miniconda3/miniconda.sh
~/miniconda3/bin/conda init bash
source ~/.bashrc
```
