# L2 Trigger Binary Protocol (L2TCP)

This document describes the binary protocol used for communication between the NectarCam L2 Trigger Embedded Server (running on the ARM-based hardware controller) and the OPC UA Bridge (or other clients).

## General Characteristics

- **Transport:** TCP/IP
- **Port:** `4242`
- **Byte Order:** Little Endian
- **Current Protocol Version:** `8` (v8 added the L2CB clock, L1A and BUSY timeout controls of L2CB firmware 032+)
- **Connection Model:** Single-client: the server accepts one connection at a time; new connections are rejected while the original remains open. The server closes a connection that sends nothing for the inactivity timeout (default 15 s, server option `-c`), so clients must send at least a `KEEPALIVE` within that time. It also closes a connection whose client stops reading replies for longer than the send timeout (default 1 s, server option `-t`).

## Protocol Header

Every message starts with a fixed-size 8-byte header.

| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `type` | `uint16` | Message type (see [Message Types](#message-types)). |
| 2 | `seq` | `uint16` | Sequence number for matching requests and responses. |
| 4 | `len` | `uint16` | Length of the payload following the header. |
| 6 | `reserved` | `uint16` | Padding for 8-byte (64 bit) alignment (currently unused). |

## HELLO Exchange (Handshake)

Before any functional commands are accepted, a version check handshake must occur. There is no version negotiation: client and server must implement exactly the same protocol version, since the message layouts are fixed per version.

1. **Client sends `HELLO` (0x07):** The payload is a `uint16` representing the client's protocol version.
2. **Server responds `HELLO` (0x07):** The payload is a `uint16` representing the server's protocol version.
3. **Version Check:**
    - If the client version matches the server version, the connection is considered **negotiated** and commands are accepted.
    - If there is a mismatch, the server sets `is_negotiated = 0` but still responds with its version, so the client can report the mismatch.
    - On a mismatch the client must close the connection. It must **not** send another `HELLO` with the server's version: claiming a version whose message layouts it does not implement would result in malformed or misinterpreted messages.

**Important:** If any message other than `HELLO` is sent before negotiation is complete, the server will respond with an `L2TCP_ERR_NOT_INITIALIZED` error and close the connection.

For a full example of the handshake and subsequent configuration, see the [Example Exchange](#example-exchange-hex) at the bottom of this document.

## Post-Connection Configuration

Immediately after a successful `HELLO` exchange, the client **must** configure the server using `L2TCP_MSG_SYS_SET_CONFIG` (0x01). The server resets its configuration state for every new connection.

Functional commands (like Power Ramp or Monitoring) may return errors or produce incomplete results until the active slots and channel masks are defined.

- **Active Slots Mask**: A bitmask where bit `N` is 1 if slot `N` is present and should be managed.
- **Immutable Masks**: An array of bitmasks (one per slot) defining channels that are "immutable" (cannot be changed by standard power and trigger enable/disable commands). This is typically used to protect channels not connected to a module.

Since the configuration is lost whenever the connection closes, a client that reconnects must send `SYS_SET_CONFIG` again before any other command.

## Slots, Channels and Units

- **Slots** are numbered 1-9 and 13-21 (18 CTDB boards). Slot bitmasks use bit `N` for slot `N`.
- **Channels** are numbered 1-15 within a slot. Channel bitmasks (power, trigger, over/under-current, immutable) use bit `N` for channel `N`; bit 0 is unused.
- All values are sent as raw hardware codes. The server clips out-of-range values to the maximum rather than returning an error.

| Quantity | Unit per code | Range (codes) | Range (physical) |
| :--- | :--- | :--- | :--- |
| Trigger delay | 32.64 ps | 0-151 | 0-4.93 ns |
| Current and current limits | 0.485 mA | 0-4095 | 0-1986 mA |
| MCF delay | 20 ns | 0-7 | 0-140 ns |
| L1 deadtime | 5 ns | 0-255 | 0-1275 ns |
| MCF threshold | 1 module | 0-511 | |
| BUSY timeout | 1 µs | 0-255 | 0-255 µs |
| L2CB timestamp | 8 ns (125 MHz clock) | 48-bit | |

## Batch Replies and Failing Boards

The batch replies (`BATCH_MONITOR_ALL`, `FAST_POLL`, `SLOW_POLL` and `L1SCALERS_POLL`) contain one entry per active slot whose readout succeeded, in slot order. A slot whose readout fails (e.g. SPI timeout on a faulty or missing CTDB) is **omitted** from the reply rather than failing the whole batch, so `count` may be less than the number of active slots. Clients should match entries to slots using each entry's `slot` field and treat an absent slot as offline. The server logs when a slot starts failing and when it recovers.

The single-slot requests `CTDB_GET_MONITORING` and `CTDB_GET_CONFIG` return `L2TCP_ERR_HARDWARE_ERROR` if the slot's readout fails.

## Message Types

| Value | Name | Description | Request Payload | Response Payload |
| :--- | :--- | :--- | :--- | :--- |
| `0x00` | `L2TCP_MSG_ACK` | Generic acknowledgment. | None | None |
| `0xFF` | `L2TCP_MSG_ERROR` | Error notification. | N/A | `Error` |
| `0x01` | `L2TCP_MSG_SYS_SET_CONFIG` | Set active slots and masks. | `System Config` | `ACK` |
| `0x02` | `L2TCP_MSG_SYS_RAMP_POWER` | Global power ramp (ON/OFF). | `Ramp (uint16)` | `ACK` |
| `0x03` | `L2TCP_MSG_SYS_EMERGENCY_OFF` | Immediate power off. | None | `ACK` |
| `0x04` | `L2TCP_MSG_SYS_SET_ALL_TRIG_EN`| Enable/disable all triggers. | `uint16` (1/0) | `ACK` |
| `0x05` | `L2TCP_MSG_SYS_SET_ALL_TRIG_DELAY`| Set delay for all channels. | `uint16` | `ACK` |
| `0x06` | `L2TCP_MSG_KEEPALIVE` | Keepalive message. | None | `ACK` |
| `0x07` | `L2TCP_MSG_HELLO` | Protocol version check. | `uint16` (version) | `uint16` (version) |
| `0x10` | `L2TCP_MSG_L2CB_GET_STATE` | Request L2CB state. | None | `L2CB State` |
| `0x11` | `L2TCP_MSG_L2CB_SET_MCF_EN` | Set MCF Enable. | `uint16` (1/0) | `ACK` |
| `0x12` | `L2TCP_MSG_L2CB_SET_GLITCH_EN` | Set Glitch Filter Enable. | `uint16` (1/0) | `ACK` |
| `0x13` | `L2TCP_MSG_L2CB_SET_TIB_BLOCK_EN`| Set TIB Block Enable. | `uint16` (1/0) | `ACK` |
| `0x14` | `L2TCP_MSG_L2CB_SET_MCF_THRESH` | Set MCF Threshold. | `uint16` | `ACK` |
| `0x15` | `L2TCP_MSG_L2CB_SET_MCF_DELAY` | Set MCF Delay. | `uint16` | `ACK` |
| `0x16` | `L2TCP_MSG_L2CB_SET_L1_DEADTIME`| Set L1 Deadtime. | `uint16` | `ACK` |
| `0x17` | `L2TCP_MSG_L2CB_SET_BUSY_ENABLE_MASK`| Set Busy Enable Mask. | `uint32` | `ACK` |
| `0x18` | `L2TCP_MSG_L2CB_SET_BUSY_ENABLE_SLOT`| Set Busy Enable for Slot. | `Slot Ctrl` | `ACK` |
| `0x19` | `L2TCP_MSG_L2CB_RESET_TIB_COUNT`| Reset TIB Event Count. | None | `ACK` |
| `0x1A` | `L2TCP_MSG_L2CB_SET_L1SCALERS_EN`| Enable/disable L1 scaler counters on all slots. | `uint16` (1/0) | `ACK` |
| `0x1B` | `L2TCP_MSG_L2CB_SET_CLOCK_SOURCE`| Select clock/PPS source: 1 = local oscillator QOSC2 (test mode), 0 = TIB. CTDB clock/PPS outputs are muted during the switch-over (up to ~1.1 s). | `uint16` (1/0) | `ACK` |
| `0x1C` | `L2TCP_MSG_L2CB_SET_L1A_BACKLOOP`| L1A back-loop: 1 = L1A generated from the up-going trigger (test mode), 0 = L1A from the TIB. | `uint16` (1/0) | `ACK` |
| `0x1D` | `L2TCP_MSG_L2CB_SET_L1A_BUSY_SEQ`| L1A / FEB-BUSY sequence: 1 = forward an L1A only after the previous L1A's FEB-BUSY cycle completed within the BUSY timeout. | `uint16` (1/0) | `ACK` |
| `0x1E` | `L2TCP_MSG_L2CB_SET_BUSY_TIMEOUT`| Set BUSY timeout (max time between L1A and FEB-BUSY). | `uint16` (µs, 0-255) | `ACK` |
| `0x1F` | `L2TCP_MSG_L2CB_CLEAR_BUSY_TIMEOUT`| Clear the sticky BUSY timeout flag (STAT bit 10). | None | `ACK` |
| `0x20` | `L2TCP_MSG_CTDB_SET_CH_POWER` | Set Channel Power. | `Channel Ctrl` | `ACK` |
| `0x21` | `L2TCP_MSG_CTDB_SET_CH_TRIG` | Set Channel Trigger. | `Channel Ctrl` | `ACK` |
| `0x22` | `L2TCP_MSG_CTDB_SET_CH_DELAY` | Set Channel Delay. | `Channel Delay` | `ACK` |
| `0x23` | `L2TCP_MSG_CTDB_SET_LIMITS` | Set CTDB Current Limits. | `CTDB Limits` | `ACK` |
| `0x30` | `L2TCP_MSG_CTDB_GET_MONITORING` | Request CTDB monitoring. | `uint16` (slot) | `Monitoring` |
| `0x31` | `L2TCP_MSG_CTDB_GET_CONFIG` | Request CTDB config. | `uint16` (slot) | `Config` |
| `0x32` | `L2TCP_MSG_BATCH_MONITOR_ALL` | Request all monitoring data. | None | `Batch Monitoring`|
| `0x33` | `L2TCP_MSG_FAST_POLL` | Combined L2CB + Monitoring. | None | `Fast Poll` |
| `0x34` | `L2TCP_MSG_SLOW_POLL` | All CTDB configurations. | None | `Batch Config` |
| `0x35` | `L2TCP_MSG_L1SCALERS_POLL` | Request L1 scaler counters for all active slots. | None | `L1 Scalers Poll` |
| `0x40` | `L2TCP_MSG_CLEAR_ARTIFACT` | Clear artifact and release its blocks. | `uint16` (id) | `ACK` |
| `0x41` | `L2TCP_MSG_APPEND_ARTIFACT` | Append block data to artifact. | `Append Block` | `ACK` |
| `0x42` | `L2TCP_MSG_VERIFY_ARTIFACT` | Verify artifact CRC32. | `Verify Artifact` | `ACK` |
| `0x43` | `L2TCP_MSG_GET_ARTIFACT_STATUS` | Get artifact status & CRC. | `uint16` (id) | `Artifact Status` |
| `0x44` | `L2TCP_MSG_FLASH_CTDB_FW` | Flash CTDB firmware from artifact 0. | `uint16` (slot) | `ACK` / `Error` |
| `0x45` | `L2TCP_MSG_FLASH_L2CB_FW` | Flash L2CB firmware from artifact 1. | None | `ACK` / `Error` |

## Payload Structures

All payloads follow the 8-byte (64-bit) header. **Note:** if you modify the message structure, ensure that the alignment of the payload fields is correct for the ARM system. Typically it is preferable to order the fields by their size, starting with the 64-bit types, then 32-bit, then 16-bit, to avoid adding padding fields. The header is 64-bits to ensure proper alignment of the payload on the ARM architecture.

### 1. Error Payload (`L2TCP_MSG_ERROR`)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `code` | `uint16` | Error code (see [Error Codes](#error-codes)). |
| 2 | `message` | `char[64]` | Human-readable error message. |

### 2. System Configuration (`L2TCP_MSG_SYS_SET_CONFIG`)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `active_slots_mask` | `uint32` | Bitmask of active slots (bits 0-31). |
| 4 | `immutable_masks` | `uint16[22]`| Per-slot masks (index 1-21). |

### 3. Simple Value Payloads (`uint16` / `uint32`)
Used for various setters (MCF Enable, Thresholds, etc.).
- **uint16**: 2 bytes.
- **uint32**: 4 bytes.

### 4. L2CB State (`L2TCP_MSG_L2CB_GET_STATE` Response)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `timestamp` | `uint64` | L2CB timestamp in 8 ns ticks (48-bit, latched from the 125 MHz hardware clock). |
| 8 | `busy_mask` | `uint32` | Current Busy bitmask for slots 1-21. |
| 12 | `busy_stuck` | `uint32` | Stuck Busy bitmask for slots 1-21. |
| 16 | `tib_input_count` | `uint32` | 32-bit TIB camera input counter. |
| 20 | `tib_output_count`| `uint32` | 32-bit TIB event output (L1A) counter. |
| 24 | `fw_rev` | `uint16` | Firmware revision (bits 15..0). |
| 26 | `ctrl_state` | `uint16` | Control state bits: 0 MCF enabled, 1 busy glitch filter, 2 TIB trigger busy block, 3 clock source local (test), 4 L1A back-loop (test), 5 L1A / FEB-BUSY sequence. |
| 28 | `mcf_threshold` | `uint16` | MCF Threshold setting (amount of L1s). |
| 30 | `mcf_delay` | `uint16` | MCF Delay window (multiples of 20ns, v14+). |
| 32 | `l1_deadtime` | `uint16` | L1 Deadtime setting (multiples of 5ns). |
| 34 | `stat` | `uint16` | Raw L2CB STAT register: bit 2 TIB busy stuck, 3 TIB_SPARE_0, 4 clock aligned to PPS, 5 PPS phase error (sticky), 6 clock/PPS outputs running, 7 TIB clock PLL locked, 8 active clock source local, 9 no stable PLL lock > 200 ms, 10 BUSY timeout (sticky). |
| 36 | `busy_timeout` | `uint16` | BUSY timeout in µs. |
| 38 | `reserved` | `uint16` | Padding for 32-bit alignment. |

### 5. Channel Control (`L2TCP_MSG_CTDB_SET_CH_POWER` / `SET_CH_TRIG`)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `slot` | `uint16` | Slot number (1-9, 13-21); must be active. |
| 2 | `channel` | `uint16` | Channel number (1-15). |
| 4 | `enable` | `uint16` | 1 = Enable, 0 = Disable. |

### 6. Channel Delay (`L2TCP_MSG_CTDB_SET_CH_DELAY`)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `slot` | `uint16` | Slot number (1-9, 13-21); must be active. |
| 2 | `channel` | `uint16` | Channel number (1-15). |
| 4 | `delay` | `uint16` | Delay code (32.64 ps steps, 0-151). |

### 7. CTDB Limits (`L2TCP_MSG_CTDB_SET_LIMITS`)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `slot` | `uint16` | Slot number (1-9, 13-21); must be active. |
| 2 | `curr_limit_min` | `uint16` | Minimum current limit code (0.485 mA steps, 0-4095). |
| 4 | `curr_limit_max` | `uint16` | Maximum current limit code (0.485 mA steps, 0-4095). |

### 7a. Slot Control (`L2TCP_MSG_L2CB_SET_BUSY_ENABLE_SLOT`)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `slot` | `uint16` | Slot number (1-9, 13-21). |
| 2 | `enable` | `uint16` | 1 = BUSY enabled, 0 = BUSY disabled. |

### 8. Monitoring Data (`L2TCP_MSG_CTDB_GET_MONITORING` Response)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `slot` | `uint16` | Slot number. |
| 2 | `ctdb_curr` | `uint16` | Current drawn by the CTDB board itself (0.485 mA steps). |
| 4 | `ch_curr` | `uint16[15]` | Current for each of the 15 channels (0.485 mA steps). |
| 34 | `over_curr_mask` | `uint16` | Bitmask of channels in over-current. |
| 36 | `under_curr_mask`| `uint16` | Bitmask of channels in under-current. |
| 38 | `pwr_enabled_mask`| `uint16` | Bitmask of channels with power enabled. |
| 40 | `ctrl` | `uint16` | CTDB control register summary; bit `0x2000` indicates L1 scalers are active. |
| 42 | `stat` | `uint16` | CTDB status register summary. |

### 9. CTDB Config (`L2TCP_MSG_CTDB_GET_CONFIG` Response)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `slot` | `uint16` | Slot number. |
| 2 | `fw_rev` | `uint16` | CTDB Firmware revision. |
| 4 | `curr_limit_min` | `uint16` | Current limit min (0.485 mA steps). |
| 6 | `curr_limit_max` | `uint16` | Current limit max (0.485 mA steps). |
| 8 | `trig_enabled_mask`| `uint16` | Bitmask of enabled triggers. |
| 10 | `trig_delays` | `uint16[15]`| Delay codes for the 15 channels (32.64 ps steps). |

### 10. Batch Monitoring (`L2TCP_MSG_BATCH_MONITOR_ALL` Response)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `count` | `uint16` | Number of monitoring entries (see [Batch Replies](#batch-replies-and-failing-boards)). |
| 2 | `entries` | `Monitoring[]` | Array of `Monitoring Data` payloads (44 bytes each). |

### 11. Fast Poll (`L2TCP_MSG_FAST_POLL` Response)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `l2cb` | `L2CB State` | Full `L2CB State` payload (40 bytes). |
| 40 | `monitor` | `Batch Mon` | Full `Batch Monitoring` payload. |

### 12. Batch Config (`L2TCP_MSG_SLOW_POLL` Response)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `count` | `uint16` | Number of config entries (see [Batch Replies](#batch-replies-and-failing-boards)). |
| 2 | `entries` | `Config[]` | Array of `CTDB Config` payloads (40 bytes each). |

### 13. L1 Scalers Poll (`L2TCP_MSG_L1SCALERS_POLL` Response)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `count` | `uint32` | Number of L1 scaler entries (see [Batch Replies](#batch-replies-and-failing-boards)). |
| 4 | `entries` | `L1 Scalers[]` | Array of `L1 Scalers` payloads, one per active slot whose readout succeeded. |

Each `L1 Scalers` entry is 68 bytes:

| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `slot` | `uint32` | Slot number. |
| 4 | `l1a_slot_count` | `uint32` | L1A scaler count for the slot. |
| 8 | `l1_channel_count` | `uint32[15]` | Per-channel L1 scaler counts for channels 1-15. |

### 14. Append Artifact Block (`L2TCP_MSG_APPEND_ARTIFACT` Request)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `address` | `uint32` | Starting memory/flash address for this block. |
| 4 | `id` | `uint16` | Artifact ID (0 = CTDB firmware, 1 = L2CB firmware). |
| 6 | `data_len` | `uint16` | Number of data bytes following (0 to 1024). |
| 8 | `data` | `uint8[]` | Raw binary chunk of size `data_len`. |

### 15. Verify Artifact (`L2TCP_MSG_VERIFY_ARTIFACT` Request)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `crc` | `uint32` | Expected IEEE 802.3 CRC32 of entire artifact (calculated over the 4-byte starting address followed by the data of each block in sequence). |
| 4 | `id` | `uint16` | Artifact ID. |
| 6 | `reserved` | `uint16` | Reserved padding. |

### 16. Artifact Status (`L2TCP_MSG_GET_ARTIFACT_STATUS` Response)
| Offset | Field | Type | Description |
| :--- | :--- | :--- | :--- |
| 0 | `total_bytes` | `uint32` | Total data bytes uploaded to artifact. |
| 4 | `crc` | `uint32` | Running CRC32 checksum (including block starting addresses). |
| 8 | `id` | `uint16` | Artifact ID. |
| 10 | `is_valid` | `uint16` | 1 if CRC verified, 0 if unverified/cleared. |

## Error Codes

| Value | Name | Description |
| :--- | :--- | :--- |
| 1 | `L2TCP_ERR_PAYLOAD_TOO_LARGE` | Payload size exceeds buffer limits. |
| 2 | `L2TCP_ERR_UNKNOWN_COMMAND` | Command ID not recognized. |
| 3 | `L2TCP_ERR_MALFORMED_PAYLOAD` | Payload does not match command requirements. |
| 4 | `L2TCP_ERR_INVALID_PARAMETER` | Invalid parameter, e.g. slot not active, channel outside 1-15, or (for `CTDB_SET_CH_POWER`, `SET_CH_TRIG` and `SET_CH_DELAY`) the channel is immutable. |
| 5 | `L2TCP_ERR_HARDWARE_ERROR` | Error communicating with the FPGA/SMC. |
| 6 | `L2TCP_ERR_NOT_INITIALIZED` | Command sent before a successful `HELLO` version check. |
| 7 | `L2TCP_ERR_ARTIFACT_INVALID` | Artifact is not verified or is invalid for flashing. |

---

## Example Exchange (Hex)

This example shows a client connecting (Version 8), configuring the standard slots (1-9 and 13-21), setting no immutable channels, and starting a power ramp.

### 1. HELLO Handshake
**Client -> Server** (Type: 0x07, Seq: 1, Len: 2, Ver: 8)
`07 00 01 00 02 00 00 00 08 00`
- `07 00`: Type (HELLO)
- `01 00`: Seq (1)
- `02 00`: Len (2)
- `00 00`: Reserved
- `08 00`: Payload (Version 8)

**Server -> Client** (Type: 0x07, Seq: 1, Len: 2, Ver: 8)
`07 00 01 00 02 00 00 00 08 00`

### 2. Configure System Slots
Standard slots are 1-9 (0x000003FE) and 13-21 (0x003FE000). Total mask: `0x003FE3FE`.
No immutable channels (all 22 masks = 0).

**Client -> Server** (Type: 0x01, Seq: 2, Len: 48, Mask: 0x003FE3FE...)
`01 00 02 00 30 00 00 00 FE E3 3F 00 00 00 ... 00 00` (the mask is followed by 44 bytes of `0x00`)
- `01 00`: Type (SYS_SET_CONFIG)
- `02 00`: Seq (2)
- `30 00`: Len (48 bytes: 4 for mask + 2*22 for array)
- `00 00`: Reserved
- `FE E3 3F 00`: `active_slots_mask` (0x003FE3FE)
- `00 00 ...`: `immutable_masks[22]` (all zeros)

**Server -> Client** (Type: 0x00, Seq: 2, Len: 0)
`00 00 02 00 00 00 00 00` (ACK)

### 3. Start Power Ramp Up
**Client -> Server** (Type: 0x02, Seq: 3, Len: 2, Enable: 1)
`02 00 03 00 02 00 00 00 01 00`
- `02 00`: Type (SYS_RAMP_POWER)
- `03 00`: Seq (3)
- `02 00`: Len (2)
- `00 00`: Reserved
- `01 00`: Payload (1 = ON)

**Server -> Client** (Type: 0x00, Seq: 3, Len: 0)
`00 00 03 00 00 00 00 00` (ACK)
