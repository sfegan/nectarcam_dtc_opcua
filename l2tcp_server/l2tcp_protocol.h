/*
 * l2tcp_protocol.h
 *
 * Binary protocol definitions for the L2 Trigger Embedded Server (L2TCP).
 * Designed for light-weight communication between the ARM-based hardware 
 * controller and the remote OPC UA bridge.
 *
 * Protocol characteristics:
 * - Binary, fixed-size or predictable length payloads.
 * - Little Endian byte order.
 * - Single-client connection model.
 *
 * Copyright 2026, Stephen Fegan <sfegan@llr.in2p3.fr>
 */

#ifndef L2TCP_PROTOCOL_H
#define L2TCP_PROTOCOL_H

#include <stdint.h>

#define L2TCP_PORT 4242
#define L2TCP_MAX_CHANNELS 15
#define L2TCP_MIN_SLOT 1
#define L2TCP_MAX_SLOT 21 // Slots used are labelled 1-9 13-21

/* --- Message Types --- */

typedef enum {
    L2TCP_MSG_ACK                     = 0x00,
    L2TCP_MSG_ERROR                   = 0xFF,

    /* System Configuration & Global Control */
    L2TCP_MSG_SYS_SET_CONFIG          = 0x01,
    L2TCP_MSG_SYS_RAMP_POWER          = 0x02,
    L2TCP_MSG_SYS_EMERGENCY_OFF       = 0x03,
    L2TCP_MSG_SYS_SET_ALL_TRIG_EN     = 0x04,
    L2TCP_MSG_SYS_SET_ALL_TRIG_DELAY  = 0x05,
    L2TCP_MSG_KEEPALIVE               = 0x06,
    L2TCP_MSG_HELLO                   = 0x07,

    /* L2CB Global Control & Monitoring */
    L2TCP_MSG_L2CB_GET_STATE          = 0x10,
    L2TCP_MSG_L2CB_SET_MCF_EN         = 0x11,
    L2TCP_MSG_L2CB_SET_GLITCH_EN      = 0x12,
    L2TCP_MSG_L2CB_SET_TIB_BLOCK_EN   = 0x13,
    L2TCP_MSG_L2CB_SET_MCF_THRESH     = 0x14,
    L2TCP_MSG_L2CB_SET_MCF_DELAY      = 0x15,
    L2TCP_MSG_L2CB_SET_L1_DEADTIME    = 0x16,
    L2TCP_MSG_L2CB_SET_BUSY_ENABLE_MASK = 0x17,
    L2TCP_MSG_L2CB_SET_BUSY_ENABLE_SLOT = 0x18,
    L2TCP_MSG_L2CB_RESET_TIB_COUNT    = 0x19,
    L2TCP_MSG_L2CB_SET_L1SCALERS_EN   = 0x1A,
    L2TCP_MSG_L2CB_SET_CLOCK_SOURCE   = 0x1B, /* v8: 1 = local oscillator (test), 0 = TIB */
    L2TCP_MSG_L2CB_SET_L1A_BACKLOOP   = 0x1C, /* v8: 1 = L1A from trigger-up (test), 0 = TIB */
    L2TCP_MSG_L2CB_SET_L1A_BUSY_SEQ   = 0x1D, /* v8: L1A / FEB-BUSY sequence enable */
    L2TCP_MSG_L2CB_SET_BUSY_TIMEOUT   = 0x1E, /* v8: BUSY timeout in us (0-255) */
    L2TCP_MSG_L2CB_CLEAR_BUSY_TIMEOUT = 0x1F, /* v8: clear sticky BUSY timeout flag */

    /* CTDB Single Channel Control */
    L2TCP_MSG_CTDB_SET_CH_POWER       = 0x20,
    L2TCP_MSG_CTDB_SET_CH_TRIG        = 0x21,
    L2TCP_MSG_CTDB_SET_CH_DELAY       = 0x22,
    L2TCP_MSG_CTDB_SET_LIMITS         = 0x23,
 
    /* Monitoring & Batch */
    L2TCP_MSG_CTDB_GET_MONITORING     = 0x30,
    L2TCP_MSG_CTDB_GET_CONFIG         = 0x31,
    L2TCP_MSG_BATCH_MONITOR_ALL       = 0x32,
    L2TCP_MSG_FAST_POLL               = 0x33,
    L2TCP_MSG_SLOW_POLL               = 0x34,
    L2TCP_MSG_L1SCALERS_POLL          = 0x35,

    /* Artifact & Firmware Management */
    L2TCP_MSG_CLEAR_ARTIFACT          = 0x40,
    L2TCP_MSG_APPEND_ARTIFACT         = 0x41,
    L2TCP_MSG_VERIFY_ARTIFACT         = 0x42,
    L2TCP_MSG_GET_ARTIFACT_STATUS     = 0x43,
    L2TCP_MSG_FLASH_CTDB_FW           = 0x44,
    L2TCP_MSG_FLASH_L2CB_FW           = 0x45
} l2tcp_msg_type_t;

/* --- Error Codes --- */

typedef enum {
    L2TCP_ERR_PAYLOAD_TOO_LARGE       = 1,
    L2TCP_ERR_UNKNOWN_COMMAND         = 2,
    L2TCP_ERR_MALFORMED_PAYLOAD       = 3,
    L2TCP_ERR_INVALID_PARAMETER       = 4,
    L2TCP_ERR_HARDWARE_ERROR          = 5,
    L2TCP_ERR_NOT_INITIALIZED         = 6,
    L2TCP_ERR_ARTIFACT_INVALID        = 7
} l2tcp_error_code_t;

#define L2TCP_PROTOCOL_VERSION 8

#define L2TCP_MAX_ARTIFACTS      2
#define L2TCP_MAX_BLOCKS         4096
#define L2TCP_BLOCK_DATA_SIZE    1024

#define L2TCP_ARTIFACT_CTDB      0
#define L2TCP_ARTIFACT_L2CB      1

/* --- Protocol Header --- */

#pragma pack(push, 1)

typedef struct {
    uint16_t type;     /* l2tcp_msg_type_t */
    uint16_t seq;      /* Sequence number for matching requests/responses */
    uint16_t len;      /* Length of payload following header (Little Endian) */
    uint16_t reserved; /* Padding for 8-byte alignment */
} l2tcp_header_t;

/* --- Payloads --- */

/* L2TCP_MSG_ERROR payload */
typedef struct {
    uint16_t code;
    char message[64];
} l2tcp_payload_error_t;

/* L2TCP_MSG_SYS_SET_CONFIG */
typedef struct {
    uint32_t active_slots_mask;       /* Bitmask of slots 0-31 */
    uint16_t immutable_masks[22];     /* One mask per slot (1-based index) */
} l2tcp_payload_sys_config_t;

/* L2TCP_MSG_SYS_RAMP_POWER */
typedef struct {
    uint16_t enable;    /* 1 = ON, 0 = OFF */
} l2tcp_payload_ramp_t;

/* L2CB Setters (Common for uint16 types) */
typedef struct {
    uint16_t value;
} l2tcp_payload_u16_t;

/* L2TCP_MSG_L2CB_GET_STATE (Response) */
typedef struct {
    uint64_t timestamp;
    uint32_t busy_mask;
    uint32_t busy_stuck;
    uint32_t tib_input_count;   /* 32-bit counter (v5+) */
    uint32_t tib_output_count;  /* 32-bit counter (v5+) */
    uint16_t fw_rev;
    uint16_t ctrl_state;
    uint16_t mcf_threshold;
    uint16_t mcf_delay;
    uint16_t l1_deadtime;
    uint16_t stat;              /* Raw L2CB STAT register (v8+) */
    uint16_t busy_timeout;      /* BUSY timeout in us (v8+) */
    uint16_t reserved;          /* Padding */
} l2tcp_payload_l2cb_state_t;

/* L2TCP_MSG_CTDB_SET_CH_POWER, L2TCP_MSG_CTDB_SET_CH_TRIG */
typedef struct {
    uint16_t slot;
    uint16_t channel;
    uint16_t enable;
} l2tcp_payload_ch_ctrl_t;

/* L2TCP_MSG_CTDB_SET_CH_DELAY */
typedef struct {
    uint16_t slot;
    uint16_t channel;
    uint16_t delay;
} l2tcp_payload_ch_delay_t;

/* L2TCP_MSG_CTDB_SET_LIMITS */
typedef struct {
    uint16_t slot;
    uint16_t curr_limit_min;
    uint16_t curr_limit_max;
} l2tcp_payload_ctdb_limits_t;

/* L2TCP_MSG_CTDB_GET_MONITORING (Request: slot u16) (Response: below) */
typedef struct {
    uint16_t slot;
    uint16_t ctdb_curr;
    uint16_t ch_curr[15];
    uint16_t over_curr_mask;
    uint16_t under_curr_mask;
    uint16_t pwr_enabled_mask;
    uint16_t ctrl;
    uint16_t stat;
} l2tcp_payload_monitoring_t;

/* L2TCP_MSG_CTDB_GET_CONFIG (Request: slot u16) (Response: below) */
typedef struct {
    uint16_t slot;
    uint16_t fw_rev;
    uint16_t curr_limit_min;
    uint16_t curr_limit_max;
    uint16_t trig_enabled_mask;
    uint16_t trig_delays[15];
} l2tcp_payload_config_t;

/* L2TCP_MSG_BATCH_MONITOR_ALL (Response) */
/* Complete batch payload with all active monitoring entries sent contiguously */
typedef struct {
    uint16_t count;
    l2tcp_payload_monitoring_t entries[L2TCP_MAX_SLOT+1];  /* Max 18 slots (1-9, 13-21) but let's be safe */
} l2tcp_payload_batch_monitor_full_t;

/* L2TCP_MSG_FAST_POLL (Response) */
typedef struct {
    l2tcp_payload_l2cb_state_t l2cb;
    l2tcp_payload_batch_monitor_full_t monitor;
} l2tcp_payload_fast_poll_t;

/* L2TCP_MSG_SLOW_POLL (Response) */
typedef struct {
    uint16_t count;
    l2tcp_payload_config_t entries[L2TCP_MAX_SLOT+1];
} l2tcp_payload_batch_config_full_t;

/* L2TCP_MSG_L1SCALERS_POLL (Response) */
typedef struct {
    uint32_t slot;
    uint32_t l1a_slot_count;
    uint32_t l1_channel_count[15];
} l2tcp_payload_l1scalers_t;

typedef struct {
    uint32_t count;
    l2tcp_payload_l1scalers_t entries[L2TCP_MAX_SLOT+1];
} l2tcp_payload_l1scalers_poll_t;

/* Artifact Payloads */

/* L2TCP_MSG_CLEAR_ARTIFACT (Request) */
typedef struct {
    uint16_t id;
} l2tcp_payload_clear_artifact_t;

/* L2TCP_MSG_APPEND_ARTIFACT (Request) */
typedef struct {
    uint32_t address;
    uint16_t id;
    uint16_t data_len;
    uint8_t data[L2TCP_BLOCK_DATA_SIZE];
} l2tcp_payload_append_artifact_t;

/* L2TCP_MSG_VERIFY_ARTIFACT (Request) */
typedef struct {
    uint32_t crc;
    uint16_t id;
    uint16_t reserved;
} l2tcp_payload_verify_artifact_t;

/* L2TCP_MSG_GET_ARTIFACT_STATUS (Response) */
typedef struct {
    uint32_t total_bytes;
    uint32_t crc;
    uint16_t id;
    uint16_t is_valid;
} l2tcp_payload_artifact_status_t;

/* --- Combined Message Structures (Header + Payload) --- */

typedef struct {
    l2tcp_header_t hdr;
} l2tcp_msg_ack_t;

typedef struct {
    l2tcp_header_t hdr;
    l2tcp_payload_error_t payload;
} l2tcp_msg_error_t;

typedef struct {
    l2tcp_header_t hdr;
    l2tcp_payload_u16_t payload;
} l2tcp_msg_hello_t;

typedef struct {
    l2tcp_header_t hdr;
    l2tcp_payload_l2cb_state_t payload;
} l2tcp_msg_l2cb_state_t;

typedef struct {
    l2tcp_header_t hdr;
    l2tcp_payload_monitoring_t payload;
} l2tcp_msg_monitoring_t;

typedef struct {
    l2tcp_header_t hdr;
    l2tcp_payload_config_t payload;
} l2tcp_msg_config_t;

typedef struct {
    l2tcp_header_t hdr;
    l2tcp_payload_batch_monitor_full_t payload;
} l2tcp_msg_batch_monitor_full_t;

typedef struct {
    l2tcp_header_t hdr;
    l2tcp_payload_fast_poll_t payload;
} l2tcp_msg_fast_poll_t;

typedef struct {
    l2tcp_header_t hdr;
    l2tcp_payload_batch_config_full_t payload;
} l2tcp_msg_batch_config_full_t;

typedef struct {
    l2tcp_header_t hdr;
    l2tcp_payload_l1scalers_poll_t payload;
} l2tcp_msg_l1scalers_poll_t;

typedef struct {
    l2tcp_header_t hdr;
    l2tcp_payload_artifact_status_t payload;
} l2tcp_msg_artifact_status_t;

#pragma pack(pop)

#endif /* L2TCP_PROTOCOL_H */
