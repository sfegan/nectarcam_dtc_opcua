/*
 * main.c
 *
 * L2 Trigger Embedded TCP Server (L2TCP)
 * Light-weight bridge between TCP and L2 Trigger HAL.
 *
 * Features:
 * - Non-blocking select() loop for network and ramp state machine.
 * - Hardware-specific power reset logic (OFF then ON) for channels in error.
 * - Batch monitoring and efficient power ramping.
 *
 * Copyright 2026, Stephen Fegan <sfegan@llr.in2p3.fr>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <time.h>
#include <signal.h>

#include "l2tcp_protocol.h"
#include "../hal/l2trig_hal.h"

/* --- Timing Macros --- */
#define TIMESPEC_DIFF_MS(start, end) \
    (((double)(end).tv_sec - (start).tv_sec) * 1000.0 + \
     ((double)(end).tv_nsec - (start).tv_nsec) / 1000000.0)

/* --- Artifact Structures & Freelist --- */

typedef struct artifact_block {
    struct artifact_block *next;
    uint32_t address;
    uint16_t len;
    uint8_t data[L2TCP_BLOCK_DATA_SIZE];
} artifact_block_t;

typedef struct {
    artifact_block_t *head;
    artifact_block_t *tail;
    uint32_t total_bytes;
    uint32_t crc;
    uint32_t block_count;
    uint16_t is_valid;
} artifact_t;

/* --- Server State --- */

static struct {
    uint32_t active_slots_mask;
    uint16_t immutable_masks[L2TCP_MAX_SLOT + 1]; // index 0 unused, slots 1-9, 13-21 used
    int ramp_delay_ms;
    int verbose;
    int client_timeout_ms;   /* Timeout for client inactivity (default 60s) */
    int recv_timeout_ms;     /* Timeout for recv() operations (default 10ms) */
    int send_timeout_ms;     /* Timeout for send() operations (default 1s) */
    
    struct {
        int active;
        int enable;
        int current_ch; /* 1-15 */
        struct timespec next_step_ts;
    } ramp;

    int listen_fd;
    int client_fd;
    int is_negotiated;               /* Handshake complete? */
    struct timespec last_activity_ts;  /* Track last client activity */

    /* Artifact State */
    artifact_t artifacts[L2TCP_MAX_ARTIFACTS];
    artifact_block_t *block_freelist;
    size_t total_blocks_allocated;
} g_server;

/* --- CRC32 (IEEE 802.3 Ethernet standard) --- */

static uint32_t g_crc32_table[256];
static int g_crc32_table_init = 0;

static void crc32_init_table(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int j = 0; j < 8; j++) {
            c = (c & 1) ? (0xEDB88320 ^ (c >> 1)) : (c >> 1);
        }
        g_crc32_table[i] = c;
    }
    g_crc32_table_init = 1;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len) {
    if (!g_crc32_table_init) crc32_init_table();
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc = g_crc32_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    }
    return ~crc;
}

/* --- Artifact Management --- */

static artifact_block_t *artifact_alloc_block(void) {
    if (g_server.block_freelist != NULL) {
        artifact_block_t *b = g_server.block_freelist;
        g_server.block_freelist = b->next;
        b->next = NULL;
        return b;
    }
    if (g_server.total_blocks_allocated < L2TCP_MAX_BLOCKS) {
        artifact_block_t *b = (artifact_block_t *)malloc(sizeof(artifact_block_t));
        if (b) {
            g_server.total_blocks_allocated++;
            b->next = NULL;
            return b;
        }
    }
    return NULL;
}

static void artifact_free_block(artifact_block_t *b) {
    if (!b) return;
    b->next = g_server.block_freelist;
    g_server.block_freelist = b;
}

static void artifact_clear(int id) {
    if (id < 0 || id >= L2TCP_MAX_ARTIFACTS) return;
    artifact_block_t *curr = g_server.artifacts[id].head;
    while (curr) {
        artifact_block_t *next = curr->next;
        artifact_free_block(curr);
        curr = next;
    }
    g_server.artifacts[id].head = NULL;
    g_server.artifacts[id].tail = NULL;
    g_server.artifacts[id].total_bytes = 0;
    g_server.artifacts[id].crc = 0;
    g_server.artifacts[id].block_count = 0;
    g_server.artifacts[id].is_valid = 0;
}

static void artifact_free_all_memory(void) {
    for (int i = 0; i < L2TCP_MAX_ARTIFACTS; i++) {
        artifact_clear(i);
    }
    while (g_server.block_freelist) {
        artifact_block_t *next = g_server.block_freelist->next;
        free(g_server.block_freelist);
        g_server.block_freelist = next;
    }
    g_server.total_blocks_allocated = 0;
}

/* --- Helpers --- */

static void get_now(struct timespec *ts) {
    clock_gettime(CLOCK_MONOTONIC, ts);
}

static size_t get_expected_payload_len(uint16_t type) {
    switch (type) {
        case L2TCP_MSG_ACK:                       return 0;
        case L2TCP_MSG_ERROR:                     return sizeof(l2tcp_payload_error_t);
        case L2TCP_MSG_SYS_SET_CONFIG:            return sizeof(l2tcp_payload_sys_config_t);
        case L2TCP_MSG_SYS_RAMP_POWER:            return sizeof(l2tcp_payload_ramp_t);
        case L2TCP_MSG_SYS_EMERGENCY_OFF:         return 0;
        case L2TCP_MSG_SYS_SET_ALL_TRIG_EN:       return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_SYS_SET_ALL_TRIG_DELAY:    return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_KEEPALIVE:                 return 0;
        case L2TCP_MSG_HELLO:                     return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_L2CB_GET_STATE:            return 0;
        case L2TCP_MSG_L2CB_SET_MCF_EN:           return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_L2CB_SET_GLITCH_EN:        return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_L2CB_SET_TIB_BLOCK_EN:     return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_L2CB_SET_MCF_THRESH:       return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_L2CB_SET_MCF_DELAY:        return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_L2CB_SET_L1_DEADTIME:      return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_L2CB_SET_BUSY_ENABLE_MASK: return 4;
        case L2TCP_MSG_L2CB_SET_BUSY_ENABLE_SLOT: return 4;
        case L2TCP_MSG_L2CB_RESET_TIB_COUNT:      return 0;
        case L2TCP_MSG_L2CB_SET_L1SCALERS_EN:     return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_L2CB_SET_CLOCK_SOURCE:     return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_L2CB_SET_L1A_BACKLOOP:     return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_L2CB_SET_L1A_BUSY_SEQ:     return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_L2CB_SET_BUSY_TIMEOUT:     return sizeof(l2tcp_payload_u16_t);
        case L2TCP_MSG_L2CB_CLEAR_BUSY_TIMEOUT:   return 0;
        case L2TCP_MSG_CTDB_SET_CH_POWER:         return sizeof(l2tcp_payload_ch_ctrl_t);
        case L2TCP_MSG_CTDB_SET_CH_TRIG:          return sizeof(l2tcp_payload_ch_ctrl_t);
        case L2TCP_MSG_CTDB_SET_CH_DELAY:         return sizeof(l2tcp_payload_ch_delay_t);
        case L2TCP_MSG_CTDB_SET_LIMITS:           return sizeof(l2tcp_payload_ctdb_limits_t);
        case L2TCP_MSG_CTDB_GET_MONITORING:       return 2;
        case L2TCP_MSG_CTDB_GET_CONFIG:           return 2;
        case L2TCP_MSG_BATCH_MONITOR_ALL:         return 0;
        case L2TCP_MSG_FAST_POLL:                 return 0;
        case L2TCP_MSG_SLOW_POLL:                 return 0;
        case L2TCP_MSG_L1SCALERS_POLL:             return 0;
        case L2TCP_MSG_CLEAR_ARTIFACT:            return sizeof(l2tcp_payload_clear_artifact_t);
        case L2TCP_MSG_APPEND_ARTIFACT:           return 0; /* Variable length */
        case L2TCP_MSG_VERIFY_ARTIFACT:           return sizeof(l2tcp_payload_verify_artifact_t);
        case L2TCP_MSG_GET_ARTIFACT_STATUS:       return sizeof(l2tcp_payload_clear_artifact_t);
        case L2TCP_MSG_FLASH_CTDB_FW:             return 2;
        case L2TCP_MSG_FLASH_L2CB_FW:             return 0;
        default: return 0;
    }
}

static int is_slot_active(int slot) {
    if (slot < L2TCP_MIN_SLOT || slot > L2TCP_MAX_SLOT) return 0;
    return (g_server.active_slots_mask & (1 << slot)) != 0;
}

static int is_valid_channel(int ch) {
    return ch >= 1 && ch <= L2TCP_MAX_CHANNELS;
}

static int is_ch_immutable(int slot, int ch) {
    if (slot < L2TCP_MIN_SLOT || slot > L2TCP_MAX_SLOT) return 1;
    if (ch < 1 || ch > 15) return 1;
    return (g_server.immutable_masks[slot] & (1 << ch)) != 0;
}

static const char* msg_type_to_str(uint16_t type) {
    switch (type) {
        case L2TCP_MSG_ACK:                       return "ACK";
        case L2TCP_MSG_ERROR:                     return "ERROR";
        case L2TCP_MSG_SYS_SET_CONFIG:            return "SYS_SET_CONFIG";
        case L2TCP_MSG_SYS_RAMP_POWER:            return "SYS_RAMP_POWER";
        case L2TCP_MSG_SYS_EMERGENCY_OFF:         return "SYS_EMERGENCY_OFF";
        case L2TCP_MSG_SYS_SET_ALL_TRIG_EN:       return "SYS_SET_ALL_TRIG_EN";
        case L2TCP_MSG_SYS_SET_ALL_TRIG_DELAY:    return "SYS_SET_ALL_TRIG_DELAY";
        case L2TCP_MSG_KEEPALIVE:                 return "KEEPALIVE";
        case L2TCP_MSG_HELLO:                     return "HELLO";
        case L2TCP_MSG_L2CB_GET_STATE:            return "L2CB_GET_STATE";
        case L2TCP_MSG_L2CB_SET_MCF_EN:           return "L2CB_SET_MCF_EN";
        case L2TCP_MSG_L2CB_SET_GLITCH_EN:        return "L2CB_SET_GLITCH_EN";
        case L2TCP_MSG_L2CB_SET_TIB_BLOCK_EN:     return "L2CB_SET_TIB_BLOCK_EN";
        case L2TCP_MSG_L2CB_SET_MCF_THRESH:       return "L2CB_SET_MCF_THRESH";
        case L2TCP_MSG_L2CB_SET_MCF_DELAY:        return "L2CB_SET_MCF_DELAY";
        case L2TCP_MSG_L2CB_SET_L1_DEADTIME:      return "L2CB_SET_L1_DEADTIME";
        case L2TCP_MSG_L2CB_SET_BUSY_ENABLE_MASK: return "L2CB_SET_BUSY_ENABLE_MASK";
        case L2TCP_MSG_L2CB_SET_BUSY_ENABLE_SLOT: return "L2CB_SET_BUSY_ENABLE_SLOT";
        case L2TCP_MSG_L2CB_RESET_TIB_COUNT:      return "L2CB_RESET_TIB_COUNT";
        case L2TCP_MSG_L2CB_SET_L1SCALERS_EN:     return "L2CB_SET_L1SCALERS_EN";
        case L2TCP_MSG_L2CB_SET_CLOCK_SOURCE:     return "L2CB_SET_CLOCK_SOURCE";
        case L2TCP_MSG_L2CB_SET_L1A_BACKLOOP:     return "L2CB_SET_L1A_BACKLOOP";
        case L2TCP_MSG_L2CB_SET_L1A_BUSY_SEQ:     return "L2CB_SET_L1A_BUSY_SEQ";
        case L2TCP_MSG_L2CB_SET_BUSY_TIMEOUT:     return "L2CB_SET_BUSY_TIMEOUT";
        case L2TCP_MSG_L2CB_CLEAR_BUSY_TIMEOUT:   return "L2CB_CLEAR_BUSY_TIMEOUT";
        case L2TCP_MSG_CTDB_SET_CH_POWER:         return "CTDB_SET_CH_POWER";
        case L2TCP_MSG_CTDB_SET_CH_TRIG:          return "CTDB_SET_CH_TRIG";
        case L2TCP_MSG_CTDB_SET_CH_DELAY:         return "CTDB_SET_CH_DELAY";
        case L2TCP_MSG_CTDB_SET_LIMITS:           return "CTDB_SET_LIMITS";
        case L2TCP_MSG_CTDB_GET_MONITORING:       return "CTDB_GET_MONITORING";
        case L2TCP_MSG_CTDB_GET_CONFIG:           return "CTDB_GET_CONFIG";
        case L2TCP_MSG_BATCH_MONITOR_ALL:         return "BATCH_MONITOR_ALL";
        case L2TCP_MSG_FAST_POLL:                 return "FAST_POLL";
        case L2TCP_MSG_SLOW_POLL:                 return "SLOW_POLL";
        case L2TCP_MSG_L1SCALERS_POLL:             return "L1SCALERS_POLL";
        case L2TCP_MSG_CLEAR_ARTIFACT:            return "CLEAR_ARTIFACT";
        case L2TCP_MSG_APPEND_ARTIFACT:           return "APPEND_ARTIFACT";
        case L2TCP_MSG_VERIFY_ARTIFACT:           return "VERIFY_ARTIFACT";
        case L2TCP_MSG_GET_ARTIFACT_STATUS:       return "GET_ARTIFACT_STATUS";
        case L2TCP_MSG_FLASH_CTDB_FW:             return "FLASH_CTDB_FW";
        case L2TCP_MSG_FLASH_L2CB_FW:             return "FLASH_L2CB_FW";
        default: return "UNKNOWN";
    }
}

static void close_client_connection(void) {
    if (g_server.client_fd != -1) {
        close(g_server.client_fd);
        g_server.client_fd = -1;
    }
    g_server.is_negotiated = 0;
    for (int i = 0; i < L2TCP_MAX_ARTIFACTS; i++) {
        artifact_clear(i);
    }
}

static int send_all(int fd, const void *buf, size_t len) {
    if (fd == -1) return -1;
    
    const uint8_t *p = (const uint8_t *)buf;
    size_t total = 0;

    while (total < len) {
        ssize_t n = send(fd, p + total, len - total, 0);
        if (n <= 0) {
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                printf("Send timeout (%dms): client not reading, closing connection\n", g_server.send_timeout_ms);
            } else if (n < 0) {
                printf("Send error: %s, closing connection\n", strerror(errno));
            } else {
                printf("Send returned 0, closing connection\n");
            }
            close_client_connection();
            return -1;
        }
        total += n;
    }
    return 0;
}

static void send_error(uint16_t seq, uint16_t code, const char *msg) {
    l2tcp_msg_error_t resp;

    if (g_server.verbose > 0) {
        printf("  -> Error: %d (%s)\n", code, msg);
    }

    resp.hdr.type = L2TCP_MSG_ERROR;
    resp.hdr.seq = seq;
    resp.hdr.len = sizeof(resp.payload);
    resp.hdr.reserved = 0;
    
    resp.payload.code = code;
    strncpy(resp.payload.message, msg, sizeof(resp.payload.message) - 1);
    resp.payload.message[sizeof(resp.payload.message) - 1] = '\0';

    send_all(g_server.client_fd, &resp, sizeof(resp));
}

static void send_ack(uint16_t seq, int show_msg) {
    if (g_server.verbose > 0 && show_msg) {
        printf("  -> ACK\n");
    }
    l2tcp_msg_ack_t resp = { { L2TCP_MSG_ACK, seq, 0, 0 } };
    send_all(g_server.client_fd, &resp, sizeof(resp));
}

/* --- Power Logic --- */

static int handle_ch_power(int slot, int ch, int enable) {
    if (!is_slot_active(slot) || is_ch_immutable(slot, ch)) return CTA_L2CB_NO_ERROR;

    int err;
    if (enable) {
        uint16_t over, under;
        if ((err = cta_ctdb_getOverCurrentErrors((uint16_t)slot, &over)) != CTA_L2CB_NO_ERROR) return err;
        if ((err = cta_ctdb_getUnderCurrentErrors((uint16_t)slot, &under)) != CTA_L2CB_NO_ERROR) return err;
        
        if ((over | under) & (1 << ch)) {
            /* Error detected: explicit OFF to reset latch */
            cta_ctdb_setPowerChannelEnabled((uint16_t)slot, (uint16_t)ch, 0);
        }
        return cta_ctdb_setPowerChannelEnabled((uint16_t)slot, (uint16_t)ch, 1);
    } else {
        return cta_ctdb_setPowerChannelEnabled((uint16_t)slot, (uint16_t)ch, 0);
    }
}

/* --- Ramp State Machine --- */

static void start_ramp(int enable) {
    g_server.ramp.active = 1;
    g_server.ramp.enable = enable;
    g_server.ramp.current_ch = 1;
    get_now(&g_server.ramp.next_step_ts);

    if (enable) {
        /* Pre-sweep: Reset channels in error before starting timed ramp */
        for (int s = L2TCP_MIN_SLOT; s <= L2TCP_MAX_SLOT; s++) {
            if (!is_slot_active(s)) continue;
            uint16_t over, under;
            cta_ctdb_getOverCurrentErrors((uint16_t)s, &over);
            cta_ctdb_getUnderCurrentErrors((uint16_t)s, &under);
            uint16_t err_mask = (over | under);
            /* Only reset errors in non-immutable channels */
            uint16_t resetable_err_mask = err_mask & ~g_server.immutable_masks[s];
            if (resetable_err_mask) {
                uint16_t pwr;
                cta_ctdb_getPowerEnabled((uint16_t)s, &pwr);
                cta_ctdb_setPowerEnabled((uint16_t)s, pwr & ~resetable_err_mask);
            }
        }
    }
}

static void process_ramp() {
    if (!g_server.ramp.active) return;

    struct timespec now;
    get_now(&now);

    if (now.tv_sec < g_server.ramp.next_step_ts.tv_sec ||
       (now.tv_sec == g_server.ramp.next_step_ts.tv_sec && now.tv_nsec < g_server.ramp.next_step_ts.tv_nsec)) {
        return;
    }

    /* Process one channel index across ALL slots */
    for (int s = L2TCP_MIN_SLOT; s <= L2TCP_MAX_SLOT; s++) {
        if (!is_slot_active(s)) continue;
        if (is_ch_immutable(s, g_server.ramp.current_ch)) continue;
        cta_ctdb_setPowerChannelEnabled((uint16_t)s, (uint16_t)g_server.ramp.current_ch, g_server.ramp.enable);
    }

    g_server.ramp.current_ch++;
    if (g_server.ramp.current_ch > 15) {
        g_server.ramp.active = 0;
        printf("Ramp complete\n");
    } else {
        /* Schedule next step */
        g_server.ramp.next_step_ts.tv_nsec += (long)g_server.ramp_delay_ms * 1000000L;
        while (g_server.ramp.next_step_ts.tv_nsec >= 1000000000L) {
            g_server.ramp.next_step_ts.tv_nsec -= 1000000000L;
            g_server.ramp.next_step_ts.tv_sec += 1;
        }
    }
}

/* --- Command Processing --- */

static int is_polling_msg(uint16_t type) {
    return (type == L2TCP_MSG_KEEPALIVE ||
            type == L2TCP_MSG_L2CB_GET_STATE ||
            type == L2TCP_MSG_CTDB_GET_MONITORING ||
            type == L2TCP_MSG_BATCH_MONITOR_ALL ||
            type == L2TCP_MSG_FAST_POLL ||
            type == L2TCP_MSG_SLOW_POLL ||
            type == L2TCP_MSG_L1SCALERS_POLL ||
            type == L2TCP_MSG_CTDB_GET_CONFIG);
}

/* --- Hardware Limits --- */
#define LIMIT_MCF_THRESH    0x01FF
#define LIMIT_MCF_DELAY     CTA_L2CB_MUDEL_MAX
#define LIMIT_L1_DEADTIME   0x00FF
#define LIMIT_TRIG_DELAY    CTA_L2CB_L1DEL_MAX // 0x0097, changed from 0x007F SJF 2026-11-10
#define LIMIT_CURR_CODE     0x0FFF

static void fill_l2cb_state(l2tcp_payload_l2cb_state_t *p) {
    p->fw_rev = cta_l2cb_getFirmwareRevision();
    p->timestamp = cta_l2cb_readTimestamp();
    uint16_t ctrl = cta_l2cb_getControlRegister();
    p->ctrl_state =
        (testBitVal16(ctrl, BIT_CTA_L2CB_CTRL_MCF_EN)                ? 0x01 : 0) |
        (testBitVal16(ctrl, BIT_CTA_L2CB_CTRL_BUSY_GLITCH_FILTER_EN) ? 0x02 : 0) |
        (testBitVal16(ctrl, BIT_CTA_L2CB_CTRL_TIB_TRIG_BUSY_BLOCK)   ? 0x04 : 0) |
        (testBitVal16(ctrl, BIT_CTA_L2CB_CTRL_CLOCK_SOURCE_LOCAL)    ? 0x08 : 0) |
        (testBitVal16(ctrl, BIT_CTA_L2CB_CTRL_L1A_BACKLOOP)          ? 0x10 : 0) |
        (testBitVal16(ctrl, BIT_CTA_L2CB_CTRL_L1A_BUSY_SEQUENCE)     ? 0x20 : 0);
    p->stat = cta_l2cb_getStatusRegister();
    p->busy_timeout = cta_l2cb_getBusyTimeout();
    p->mcf_threshold = cta_l2cb_getMCFThreshold();
    p->mcf_delay = cta_l2cb_getMCFDelay();
    p->l1_deadtime = cta_l2cb_getL1Deadtime();
    
    p->tib_input_count = cta_l2cb_getTIBCameraInputCount();
    p->tib_output_count = cta_l2cb_getTIBEventOutputCount();

    p->busy_mask = cta_l2cb_getBusyEnableMask();
    p->busy_stuck = cta_l2cb_getBusyStuck();
    p->reserved = 0;
}

/* --- Per-slot readout helpers --- */

/*
 * Batch replies (BATCH_MONITOR_ALL, FAST_POLL, SLOW_POLL, L1SCALERS_POLL) omit
 * any slot whose readout fails, rather than failing the whole batch, so that one
 * faulty CTDB does not blind monitoring of the rest of the crate. The client sees
 * the slot as absent (offline). These masks track which slots are currently
 * failing so that failures and recoveries are logged once, not on every poll.
 */
static uint32_t g_failed_slots_monitor = 0;
static uint32_t g_failed_slots_config = 0;
static uint32_t g_failed_slots_l1scalers = 0;

static void note_slot_status(uint32_t *failed_mask, int slot, int err, const char *what) {
    uint32_t bit = 1U << slot;
    if (err != CTA_L2CB_NO_ERROR) {
        if (!(*failed_mask & bit)) {
            printf("S%d %s readout failed (%s), omitting slot from batch replies until it recovers\n",
                   slot, what, cta_l2cb_getErrorString(err));
            *failed_mask |= bit;
        }
    } else if (*failed_mask & bit) {
        printf("S%d %s readout recovered\n", slot, what);
        *failed_mask &= ~bit;
    }
}

/* Read monitoring data for one slot. Returns the last HAL error, if any. */
static int read_slot_monitoring(uint16_t s, l2tcp_payload_monitoring_t *resp) {
    int err, last_err = CTA_L2CB_NO_ERROR;
    memset(resp, 0, sizeof(*resp));
    resp->slot = s;
    if ((err = cta_ctdb_getPowerCurrent(s, 0, &resp->ctdb_curr)) != CTA_L2CB_NO_ERROR) last_err = err;
    for (int i = 0; i < 15; i++) {
        if ((err = cta_ctdb_getPowerCurrent(s, (uint16_t)(i + 1), &resp->ch_curr[i])) != CTA_L2CB_NO_ERROR) last_err = err;
    }
    if ((err = cta_ctdb_getOverCurrentErrors(s, &resp->over_curr_mask)) != CTA_L2CB_NO_ERROR) last_err = err;
    if ((err = cta_ctdb_getUnderCurrentErrors(s, &resp->under_curr_mask)) != CTA_L2CB_NO_ERROR) last_err = err;
    if ((err = cta_ctdb_getPowerEnabled(s, &resp->pwr_enabled_mask)) != CTA_L2CB_NO_ERROR) last_err = err;
    if ((err = cta_ctdb_getSlaveRegister(s, ADDR_CTA_CTDB_CTRL, &resp->ctrl)) != CTA_L2CB_NO_ERROR) last_err = err;
    if ((err = cta_ctdb_getSlaveRegister(s, ADDR_CTA_CTDB_STAT, &resp->stat)) != CTA_L2CB_NO_ERROR) last_err = err;
    return last_err;
}

/* Read configuration data for one slot. Returns the last HAL error, if any. */
static int read_slot_config(uint16_t s, l2tcp_payload_config_t *resp) {
    int err, last_err = CTA_L2CB_NO_ERROR;
    memset(resp, 0, sizeof(*resp));
    resp->slot = s;
    if ((err = cta_ctdb_getFirmwareRevision(s, &resp->fw_rev)) != CTA_L2CB_NO_ERROR) last_err = err;
    if ((err = cta_ctdb_getPowerCurrentMin(s, &resp->curr_limit_min)) != CTA_L2CB_NO_ERROR) last_err = err;
    if ((err = cta_ctdb_getPowerCurrentMax(s, &resp->curr_limit_max)) != CTA_L2CB_NO_ERROR) last_err = err;
    resp->trig_enabled_mask = cta_l2cb_getL1TriggerEnabled(s);
    for (int i = 0; i < 15; i++) {
        uint16_t delay_val = 0;
        if ((err = cta_l2cb_getL1TriggerDelay_err(s, (uint16_t)(i + 1), &delay_val)) != CTA_L2CB_NO_ERROR) last_err = err;
        resp->trig_delays[i] = delay_val;
    }
    return last_err;
}

/* Read L1A and L1 scaler counters for one slot. Returns the last HAL error, if any. */
static int read_slot_l1scalers(uint16_t s, l2tcp_payload_l1scalers_t *resp) {
    int err, last_err = CTA_L2CB_NO_ERROR;
    memset(resp, 0, sizeof(*resp));
    resp->slot = (uint32_t)s;
    if ((err = cta_ctdb_readL1Counter(s, 0, &resp->l1a_slot_count)) != CTA_L2CB_NO_ERROR) last_err = err;
    for (int i = 0; i < 15; i++) {
        if ((err = cta_ctdb_readL1Counter(s, (uint16_t)(i + 1), &resp->l1_channel_count[i])) != CTA_L2CB_NO_ERROR) last_err = err;
    }
    return last_err;
}

static void handle_request() {
    l2tcp_header_t hdr;
    struct timespec trecv0, trecv1, tproc;
    if (g_server.verbose > 2) get_now(&trecv0);

    ssize_t n = recv(g_server.client_fd, &hdr, sizeof(hdr), MSG_WAITALL);
    if (n <= 0) {
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                printf("Header recv timeout, closing connection to avoid desynchronization\n");
            } else {
                printf("Header recv error: %s, closing connection\n", strerror(errno));
            }
        } else {
            printf("Client disconnected (0 bytes read)\n");
        }
        close_client_connection();
        return;
    }
    
    if (n != sizeof(hdr)) {
        printf("Incomplete header: received %zd bytes, expected %zu bytes, closing connection\n", n, sizeof(hdr));
        close_client_connection();
        return;
    }

    /* Update last activity timestamp */
    get_now(&g_server.last_activity_ts);

    uint8_t buffer[4096] __attribute__((aligned(4)));
    int len_ok = 0;
    if (hdr.type == L2TCP_MSG_APPEND_ARTIFACT) {
        len_ok = (hdr.len >= 8 && hdr.len <= (8 + L2TCP_BLOCK_DATA_SIZE));
    } else {
        size_t expected_len = get_expected_payload_len(hdr.type);
        len_ok = (hdr.len == expected_len);
    }

    if (!len_ok) {
        printf("Payload length mismatch for %s: received %d bytes\n", 
               msg_type_to_str(hdr.type), hdr.len);
        send_error(hdr.seq, L2TCP_ERR_MALFORMED_PAYLOAD, "Payload length mismatch");
        /* Skip rest of payload if any, or just close to be safe from desync */
        close_client_connection();
        return;
    }

    if (hdr.len > sizeof(buffer)) {
        send_error(hdr.seq, L2TCP_ERR_PAYLOAD_TOO_LARGE, "Payload too large");
        return;
    }

    if (hdr.len > 0) {
        n = recv(g_server.client_fd, buffer, hdr.len, MSG_WAITALL);
        if (n < 0) {
            /* recv timeout or error on payload - close connection */
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                printf("Payload recv timeout, closing connection\n");
            } else {
                printf("Payload recv error: %s, closing connection\n", strerror(errno));
            }
            close_client_connection();
            return;
        }
        if (n != hdr.len) {
            printf("Incomplete payload: received %zd bytes, expected %d bytes, closing connection\n", n, hdr.len);
            close_client_connection();
            return;
        }
    }

    if (g_server.verbose > 2) get_now(&trecv1);

    int show_msg = g_server.verbose > 1 || (g_server.verbose > 0 && !is_polling_msg(hdr.type));

    if (show_msg) {
        printf("REQ: %s (seq: %d, len: %d)", msg_type_to_str(hdr.type), hdr.seq, hdr.len);
        switch (hdr.type) {
            case L2TCP_MSG_SYS_SET_CONFIG: 
                printf(" mask: 0x%08x", ((l2tcp_payload_sys_config_t*)buffer)->active_slots_mask); 
                break;
            case L2TCP_MSG_SYS_RAMP_POWER: 
                printf(" en: %d", ((l2tcp_payload_ramp_t*)buffer)->enable); 
                break;
            case L2TCP_MSG_SYS_SET_ALL_TRIG_EN:
            case L2TCP_MSG_SYS_SET_ALL_TRIG_DELAY:
            case L2TCP_MSG_L2CB_SET_MCF_EN:
            case L2TCP_MSG_L2CB_SET_GLITCH_EN:
            case L2TCP_MSG_L2CB_SET_TIB_BLOCK_EN:
            case L2TCP_MSG_L2CB_SET_MCF_THRESH:
            case L2TCP_MSG_L2CB_SET_MCF_DELAY:
            case L2TCP_MSG_L2CB_SET_L1_DEADTIME:
            case L2TCP_MSG_L2CB_SET_L1SCALERS_EN: 
            case L2TCP_MSG_L2CB_SET_CLOCK_SOURCE:
            case L2TCP_MSG_L2CB_SET_L1A_BACKLOOP:
            case L2TCP_MSG_L2CB_SET_L1A_BUSY_SEQ:
            case L2TCP_MSG_L2CB_SET_BUSY_TIMEOUT:
                printf(" val: %d", ((l2tcp_payload_u16_t*)buffer)->value); 
                break;
            case L2TCP_MSG_L2CB_SET_BUSY_ENABLE_MASK: 
                printf(" val: 0x%08x", *((uint32_t*)buffer)); 
                break;
            case L2TCP_MSG_L2CB_SET_BUSY_ENABLE_SLOT: 
                printf(" S%d en: %d", ((uint16_t*)buffer)[0], ((uint16_t*)buffer)[1]); 
                break;
            case L2TCP_MSG_CTDB_SET_CH_POWER:
            case L2TCP_MSG_CTDB_SET_CH_TRIG: 
                printf(" S%dC%d en: %d", ((l2tcp_payload_ch_ctrl_t*)buffer)->slot, ((l2tcp_payload_ch_ctrl_t*)buffer)->channel, ((l2tcp_payload_ch_ctrl_t*)buffer)->enable); 
                break;
            case L2TCP_MSG_CTDB_SET_CH_DELAY: 
                printf(" S%dC%d delay: %d", ((l2tcp_payload_ch_delay_t*)buffer)->slot, ((l2tcp_payload_ch_delay_t*)buffer)->channel, ((l2tcp_payload_ch_delay_t*)buffer)->delay); 
                break;
            case L2TCP_MSG_CTDB_SET_LIMITS: 
                printf(" S%d min: %d, max: %d", ((l2tcp_payload_ctdb_limits_t*)buffer)->slot, ((l2tcp_payload_ctdb_limits_t*)buffer)->curr_limit_min, ((l2tcp_payload_ctdb_limits_t*)buffer)->curr_limit_max); 
                break;
            case L2TCP_MSG_CTDB_GET_MONITORING:
            case L2TCP_MSG_CTDB_GET_CONFIG: 
                printf(" slot: %d", ((uint16_t*)buffer)[0]); 
                break;
            case L2TCP_MSG_CLEAR_ARTIFACT:
            case L2TCP_MSG_GET_ARTIFACT_STATUS:
                printf(" id: %d", ((l2tcp_payload_clear_artifact_t*)buffer)->id);
                break;
            case L2TCP_MSG_APPEND_ARTIFACT: {
                l2tcp_payload_append_artifact_t *p = (l2tcp_payload_append_artifact_t*)buffer;
                printf(" id: %d, addr: 0x%08x, len: %d", p->id, p->address, p->data_len);
                break;
            }
            case L2TCP_MSG_VERIFY_ARTIFACT: {
                l2tcp_payload_verify_artifact_t *p = (l2tcp_payload_verify_artifact_t*)buffer;
                printf(" id: %d, crc: 0x%08x", p->id, p->crc);
                break;
            }
            case L2TCP_MSG_FLASH_CTDB_FW:
                printf(" slot: %d", ((l2tcp_payload_u16_t*)buffer)->value);
                break;
            case L2TCP_MSG_FLASH_L2CB_FW:
            case L2TCP_MSG_L2CB_RESET_TIB_COUNT:
            case L2TCP_MSG_L2CB_CLEAR_BUSY_TIMEOUT:
            default:
                // nothing to print here
                break;
        }
        printf("\n");
    }

    switch (hdr.type) {
        case L2TCP_MSG_HELLO: {
            l2tcp_payload_u16_t *p = (l2tcp_payload_u16_t *)buffer;
            if (p->value == L2TCP_PROTOCOL_VERSION) {
                g_server.is_negotiated = 1;
                if (g_server.verbose > 0) printf("  [DEBUG] Negotiation SUCCESS, version matches\n");
            } else {
                g_server.is_negotiated = 0;
                if (g_server.verbose > 0) printf("  [DEBUG] Negotiation FAIL, version mismatch (%d != %d)\n", p->value, L2TCP_PROTOCOL_VERSION);
            }
            
            l2tcp_msg_hello_t resp;
            resp.hdr.type = L2TCP_MSG_HELLO;
            resp.hdr.seq = hdr.seq;
            resp.hdr.len = sizeof(l2tcp_payload_u16_t);
            resp.hdr.reserved = 0;
            resp.payload.value = L2TCP_PROTOCOL_VERSION;
            
            if (g_server.verbose > 0) {
                printf("  -> HELLO (ver: %d, negotiated: %d)\n", resp.payload.value, g_server.is_negotiated);
            }

            send_all(g_server.client_fd, &resp, sizeof(resp));

            if (g_server.verbose > 2) {
                get_now(&tproc);
                printf("  [DEBUG] HELLO: recv=%.2fms, proc=%.2fms\n", 
                       TIMESPEC_DIFF_MS(trecv0, trecv1), TIMESPEC_DIFF_MS(trecv1, tproc));
            }
            return;
        }
        default:
            if (!g_server.is_negotiated) {
                if (g_server.verbose > 0) printf("  [DEBUG] Rejecting %s - not negotiated\n", msg_type_to_str(hdr.type));
                send_error(hdr.seq, L2TCP_ERR_NOT_INITIALIZED, "Connection not initialized (HELLO required)");
                close_client_connection();
                return;
            }
            break;
    }

    switch (hdr.type) {
        case L2TCP_MSG_SYS_SET_CONFIG: {
            l2tcp_payload_sys_config_t *p = (l2tcp_payload_sys_config_t *)buffer;
            uint32_t validated_mask = p->active_slots_mask & cta_l2cb_validSlotMask();
            g_server.active_slots_mask = validated_mask;
            memcpy(g_server.immutable_masks, p->immutable_masks, sizeof(g_server.immutable_masks));
            
            printf("Configured active slots: ");
            int first_slot = 1;
            for (int s = L2TCP_MIN_SLOT; s <= L2TCP_MAX_SLOT; s++) {
                if (g_server.active_slots_mask & (1 << s)) {
                    printf("%s%d", first_slot ? "" : ", ", s);
                    first_slot = 0;
                }
            }
            if (first_slot) printf("none");
            printf(" (mask: 0x%08x)\n", g_server.active_slots_mask);

            printf("Immutable channels: ");
            int first_imm = 1;
            for (int s = L2TCP_MIN_SLOT; s <= L2TCP_MAX_SLOT; s++) {
                if (g_server.active_slots_mask & (1 << s)) {
                    for (int ch = 1; ch <= 15; ch++) {
                        if (g_server.immutable_masks[s] & (1 << ch)) {
                            printf("%sS%dC%d", first_imm ? "" : ", ", s, ch);
                            first_imm = 0;
                        }
                    }
                }
            }
            if (first_imm) printf("none");
            printf("\n");

            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_SYS_RAMP_POWER: {
            l2tcp_payload_ramp_t *p = (l2tcp_payload_ramp_t *)buffer;
            if (g_server.active_slots_mask == 0) {
                send_error(hdr.seq, L2TCP_ERR_MALFORMED_PAYLOAD, "No active slots configured");
            } else {
                start_ramp(p->enable);
                send_ack(hdr.seq, show_msg);
            }
            break;
        }
        case L2TCP_MSG_SYS_EMERGENCY_OFF: {
            cta_ctdb_setPowerEnabledToAll(0);
            g_server.ramp.active = 0;
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_SYS_SET_ALL_TRIG_EN: {
            uint16_t enable = ((l2tcp_payload_u16_t*)buffer)->value;
            for (int s = L2TCP_MIN_SLOT; s <= L2TCP_MAX_SLOT; s++) {
                if (!is_slot_active(s)) continue;
                uint16_t current_mask = cta_l2cb_getL1TriggerEnabled((uint16_t)s);
                uint16_t immutable_mask = g_server.immutable_masks[s];
                uint16_t new_mask;
                if (enable) {
                    new_mask = current_mask | (0xFFFE & ~immutable_mask);
                } else {
                    new_mask = current_mask & (0x0001 | immutable_mask);
                }
                cta_l2cb_setL1TriggerEnabled((uint16_t)s, new_mask);
            }
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_SYS_SET_ALL_TRIG_DELAY: {
            uint16_t delay = ((l2tcp_payload_u16_t*)buffer)->value;
            if (delay > LIMIT_TRIG_DELAY) delay = LIMIT_TRIG_DELAY;
            int err_count = 0;
            int last_err = CTA_L2CB_NO_ERROR;
            for (int s = L2TCP_MIN_SLOT; s <= L2TCP_MAX_SLOT; s++) {
                if (!is_slot_active(s)) continue;
                for (int ch = 1; ch <= 15; ch++) {
                    if (is_ch_immutable(s, ch)) continue;
                    int err = cta_l2cb_setL1TriggerDelay((uint16_t)s, (uint16_t)ch, delay);
                    if (err != CTA_L2CB_NO_ERROR) {
                        err_count++;
                        last_err = err;
                    }
                }
            }
            if (err_count > 0) {
                char errmsg[64];
                snprintf(errmsg, sizeof(errmsg), "Fail %d ch (Last: %s)", err_count, cta_l2cb_getErrorString(last_err));
                send_error(hdr.seq, L2TCP_ERR_HARDWARE_ERROR, errmsg);
            } else {
                send_ack(hdr.seq, show_msg);
            }
            break;
        }
        case L2TCP_MSG_L2CB_GET_STATE: {
            l2tcp_msg_l2cb_state_t resp;
            resp.hdr.type = L2TCP_MSG_L2CB_GET_STATE;
            resp.hdr.seq = hdr.seq;
            resp.hdr.len = sizeof(l2tcp_payload_l2cb_state_t);
            resp.hdr.reserved = 0;

            fill_l2cb_state(&resp.payload);
            
            if (g_server.verbose > 1) printf("  -> L2CB STATE (fw: 0x%04x, ts: %llu, tib_in: %u, tib_out: %u)\n", 
                resp.payload.fw_rev, (unsigned long long)resp.payload.timestamp, resp.payload.tib_input_count, resp.payload.tib_output_count);

            send_all(g_server.client_fd, &resp, sizeof(resp));
            break;        
        }
        case L2TCP_MSG_L2CB_SET_MCF_EN:
            cta_l2cb_setMCFEnabled(((l2tcp_payload_u16_t*)buffer)->value);
            send_ack(hdr.seq, show_msg);
            break;
        case L2TCP_MSG_L2CB_SET_GLITCH_EN:
            cta_l2cb_setBusyGlitchFilterEnabled(((l2tcp_payload_u16_t*)buffer)->value);
            send_ack(hdr.seq, show_msg);
            break;
        case L2TCP_MSG_L2CB_SET_TIB_BLOCK_EN:
            cta_l2cb_setTIBTriggerBusyBlockEnabled(((l2tcp_payload_u16_t*)buffer)->value);
            send_ack(hdr.seq, show_msg);
            break;
        case L2TCP_MSG_L2CB_SET_MCF_THRESH: {
            uint16_t val = ((l2tcp_payload_u16_t*)buffer)->value;
            if (val > LIMIT_MCF_THRESH) val = LIMIT_MCF_THRESH;
            cta_l2cb_setMCFThreshold(val);
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_L2CB_SET_MCF_DELAY: {
            uint16_t val = ((l2tcp_payload_u16_t*)buffer)->value;
            if (val > LIMIT_MCF_DELAY) val = LIMIT_MCF_DELAY;
            cta_l2cb_setMCFDelay(val);
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_L2CB_SET_L1_DEADTIME: {
            uint16_t val = ((l2tcp_payload_u16_t*)buffer)->value;
            if (val > LIMIT_L1_DEADTIME) val = LIMIT_L1_DEADTIME;
            cta_l2cb_setL1Deadtime(val);
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_L2CB_SET_BUSY_ENABLE_MASK: {
            uint32_t mask = *((uint32_t*)buffer);
            cta_l2cb_setBusyEnableMask(mask);
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_L2CB_SET_BUSY_ENABLE_SLOT: {
            uint16_t slot = ((uint16_t*)buffer)[0];
            uint16_t on = ((uint16_t*)buffer)[1];
            cta_l2cb_setBusyEnableSlot(slot, (int)on);
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_L2CB_RESET_TIB_COUNT: {
            cta_l2cb_resetTIBCounters();
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_L2CB_SET_CLOCK_SOURCE: {
            uint16_t local = ((l2tcp_payload_u16_t*)buffer)->value ? 1 : 0;
            printf("Clock source set to %s (CTDB clock/PPS muted during switch-over)\n",
                   local ? "local oscillator (test mode)" : "TIB");
            cta_l2cb_setClockSourceLocal(local);
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_L2CB_SET_L1A_BACKLOOP: {
            uint16_t on = ((l2tcp_payload_u16_t*)buffer)->value ? 1 : 0;
            printf("L1A back-loop %s\n", on ? "enabled (test mode)" : "disabled");
            cta_l2cb_setL1ABackloopEnabled(on);
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_L2CB_SET_L1A_BUSY_SEQ:
            cta_l2cb_setL1ABusySequenceEnabled(((l2tcp_payload_u16_t*)buffer)->value ? 1 : 0);
            send_ack(hdr.seq, show_msg);
            break;
        case L2TCP_MSG_L2CB_SET_BUSY_TIMEOUT: {
            uint16_t val = ((l2tcp_payload_u16_t*)buffer)->value;
            if (val > CTA_L2CB_BUSY_TIMEOUT_MAX) val = CTA_L2CB_BUSY_TIMEOUT_MAX;
            cta_l2cb_setBusyTimeout(val);
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_L2CB_CLEAR_BUSY_TIMEOUT:
            cta_l2cb_clearBusyTimeoutError();
            send_ack(hdr.seq, show_msg);
            break;
        case L2TCP_MSG_L2CB_SET_L1SCALERS_EN: {
            l2tcp_payload_u16_t *p = (l2tcp_payload_u16_t *)buffer;
            if (p->value) {
                cta_ctdb_startAllL1Counters();
            } else {
                cta_ctdb_stopAllL1Counters();
            }
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_CTDB_SET_CH_POWER: {
            l2tcp_payload_ch_ctrl_t *p = (l2tcp_payload_ch_ctrl_t *)buffer;
            if (!is_slot_active(p->slot)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Slot not active");
            } else if (!is_valid_channel(p->channel)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Invalid channel");
            } else if (is_ch_immutable((int)p->slot, (int)p->channel)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Channel is immutable");
            } else {
                int err = handle_ch_power((int)p->slot, (int)p->channel, (int)p->enable);
                if (err != CTA_L2CB_NO_ERROR) {
                    send_error(hdr.seq, L2TCP_ERR_HARDWARE_ERROR, cta_l2cb_getErrorString(err));
                } else {
                    send_ack(hdr.seq, show_msg);
                }
            }
            break;
        }
        case L2TCP_MSG_CTDB_SET_CH_TRIG: {
            l2tcp_payload_ch_ctrl_t *p = (l2tcp_payload_ch_ctrl_t *)buffer;
            if (!is_slot_active(p->slot)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Slot not active");
            } else if (!is_valid_channel(p->channel)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Invalid channel");
            } else if (is_ch_immutable((int)p->slot, (int)p->channel)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Channel is immutable");
            } else {
                int err = cta_l2cb_setL1TriggerChannelEnabled(p->slot, p->channel, p->enable);
                if (err != CTA_L2CB_NO_ERROR) {
                    send_error(hdr.seq, L2TCP_ERR_HARDWARE_ERROR, cta_l2cb_getErrorString(err));
                } else {
                    send_ack(hdr.seq, show_msg);
                }
            }
            break;
        }
        case L2TCP_MSG_CTDB_SET_CH_DELAY: {
            l2tcp_payload_ch_delay_t *p = (l2tcp_payload_ch_delay_t *)buffer;
            if (!is_slot_active(p->slot)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Slot not active");
            } else if (!is_valid_channel(p->channel)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Invalid channel");
            } else if (is_ch_immutable((int)p->slot, (int)p->channel)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Channel is immutable");
            } else {
                uint16_t delay = p->delay;
                if (delay > LIMIT_TRIG_DELAY) delay = LIMIT_TRIG_DELAY;
                int err = cta_l2cb_setL1TriggerDelay(p->slot, p->channel, delay);
                if (err != CTA_L2CB_NO_ERROR) {
                    send_error(hdr.seq, L2TCP_ERR_HARDWARE_ERROR, cta_l2cb_getErrorString(err));
                } else {
                    send_ack(hdr.seq, show_msg);
                }
            }
            break;
        }
        case L2TCP_MSG_CTDB_SET_LIMITS: {
            l2tcp_payload_ctdb_limits_t *p = (l2tcp_payload_ctdb_limits_t *)buffer;
            if (!is_slot_active(p->slot)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Slot not active");
            } else {
                uint16_t min = p->curr_limit_min;
                uint16_t max = p->curr_limit_max;
                if (min > LIMIT_CURR_CODE) min = LIMIT_CURR_CODE;
                if (max > LIMIT_CURR_CODE) max = LIMIT_CURR_CODE;
                int err1 = cta_ctdb_setPowerCurrentMin(p->slot, min);
                int err2 = cta_ctdb_setPowerCurrentMax(p->slot, max);
                if (err1 != CTA_L2CB_NO_ERROR || err2 != CTA_L2CB_NO_ERROR) {
                    send_error(hdr.seq, L2TCP_ERR_HARDWARE_ERROR, cta_l2cb_getErrorString(err1 != CTA_L2CB_NO_ERROR ? err1 : err2));
                } else {
                    send_ack(hdr.seq, show_msg);
                }
            }
            break;
        }
        case L2TCP_MSG_CTDB_GET_MONITORING: {
            uint16_t slot = ((uint16_t*)buffer)[0];
            if (!is_slot_active((int)slot)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Slot not active");
            } else {
                l2tcp_msg_monitoring_t resp;
                memset(&resp, 0, sizeof(resp));
                resp.hdr.type = L2TCP_MSG_CTDB_GET_MONITORING;
                resp.hdr.seq = hdr.seq;
                resp.hdr.len = sizeof(l2tcp_payload_monitoring_t);
                resp.hdr.reserved = 0;

                l2tcp_payload_monitoring_t payload;
                int last_err = read_slot_monitoring(slot, &payload);
                resp.payload = payload;

                if (last_err != CTA_L2CB_NO_ERROR) {
                    send_error(hdr.seq, L2TCP_ERR_HARDWARE_ERROR, cta_l2cb_getErrorString(last_err));
                } else {
                    if (g_server.verbose > 1) printf("  -> MONITORING S%d\n", slot);
                    send_all(g_server.client_fd, &resp, sizeof(resp));
                }
            }
            break;
        }
        case L2TCP_MSG_BATCH_MONITOR_ALL: {
            struct timespec t0, t1, t2;
            if (g_server.verbose > 2) get_now(&t0);

            /* Use static buffer to avoid large stack allocation on embedded systems */
            static l2tcp_msg_batch_monitor_full_t msg;
            memset(&msg, 0, sizeof(msg));

            /* Slots whose readout fails are omitted (see note_slot_status) */
            int count = 0;
            for (int s = L2TCP_MIN_SLOT; s <= L2TCP_MAX_SLOT; s++) {
                if (!is_slot_active(s)) continue;

                struct timespec ts0;
                if (g_server.verbose > 2) get_now(&ts0);

                int err = read_slot_monitoring((uint16_t)s, &msg.payload.entries[count]);
                note_slot_status(&g_failed_slots_monitor, s, err, "monitoring");
                if (err == CTA_L2CB_NO_ERROR) count++;

                if (g_server.verbose > 2) {
                    struct timespec ts1;
                    get_now(&ts1);
                    printf("    [DEBUG] S%02d: %.2fms\n", s, TIMESPEC_DIFF_MS(ts0, ts1));
                }
            }
            msg.payload.count = (uint16_t)count;

            if (g_server.verbose > 2) get_now(&t1);

            /* Calculate actual payload size: count (u16) + populated entries */
            uint16_t payload_size = (uint16_t)(sizeof(uint16_t) + count * sizeof(l2tcp_payload_monitoring_t));
            
            msg.hdr.type = L2TCP_MSG_BATCH_MONITOR_ALL;
            msg.hdr.seq = hdr.seq;
            msg.hdr.len = payload_size;
            msg.hdr.reserved = 0;

            if (g_server.verbose > 1) printf("  -> BATCH MONITOR (%d slots, %u bytes)\n", count, payload_size);

            /* Send header + complete batch payload atomically */
            send_all(g_server.client_fd, &msg, sizeof(l2tcp_header_t) + payload_size);

            if (g_server.verbose > 2) {
                get_now(&t2);
                printf("  [DEBUG] BATCH_MONITOR_ALL: collect=%.2fms, send=%.2fms, total=%.2fms\n",
                       TIMESPEC_DIFF_MS(t0, t1), TIMESPEC_DIFF_MS(t1, t2), TIMESPEC_DIFF_MS(t0, t2));
            }
            break;
        }
        case L2TCP_MSG_FAST_POLL: {
            struct timespec t0, t1, t2;
            if (g_server.verbose > 2) get_now(&t0);

            static l2tcp_msg_fast_poll_t msg;
            memset(&msg, 0, sizeof(msg));

            /* Part 1: L2CB State */
            fill_l2cb_state(&msg.payload.l2cb);

            /* Part 2: Batch Monitoring (slots whose readout fails are omitted) */
            int count = 0;
            for (int s = L2TCP_MIN_SLOT; s <= L2TCP_MAX_SLOT; s++) {
                if (!is_slot_active(s)) continue;
                int err = read_slot_monitoring((uint16_t)s, &msg.payload.monitor.entries[count]);
                note_slot_status(&g_failed_slots_monitor, s, err, "monitoring");
                if (err == CTA_L2CB_NO_ERROR) count++;
            }
            msg.payload.monitor.count = (uint16_t)count;

            if (g_server.verbose > 2) get_now(&t1);

            uint16_t monitor_payload_size = (uint16_t)(sizeof(uint16_t) + count * sizeof(l2tcp_payload_monitoring_t));
            uint16_t total_payload_size = (uint16_t)(sizeof(l2tcp_payload_l2cb_state_t) + monitor_payload_size);

            msg.hdr.type = L2TCP_MSG_FAST_POLL;
            msg.hdr.seq = hdr.seq;
            msg.hdr.len = total_payload_size;
            msg.hdr.reserved = 0;

            if (g_server.verbose > 1) printf("  -> FAST POLL (%d slots, %u bytes)\n", count, total_payload_size);

            send_all(g_server.client_fd, &msg, sizeof(l2tcp_header_t) + total_payload_size);

            if (g_server.verbose > 2) {
                get_now(&t2);
                printf("  [DEBUG] FAST_POLL: collect=%.2fms, send=%.2fms, total=%.2fms\n",
                       TIMESPEC_DIFF_MS(t0, t1), TIMESPEC_DIFF_MS(t1, t2), TIMESPEC_DIFF_MS(t0, t2));
            }
            break;
        }
        case L2TCP_MSG_SLOW_POLL: {
            struct timespec t0, t1, t2;
            if (g_server.verbose > 2) get_now(&t0);

            static l2tcp_msg_batch_config_full_t msg;
            memset(&msg, 0, sizeof(msg));

            /* Slots whose readout fails are omitted (see note_slot_status) */
            int count = 0;
            for (int s = L2TCP_MIN_SLOT; s <= L2TCP_MAX_SLOT; s++) {
                if (!is_slot_active(s)) continue;
                int err = read_slot_config((uint16_t)s, &msg.payload.entries[count]);
                note_slot_status(&g_failed_slots_config, s, err, "config");
                if (err == CTA_L2CB_NO_ERROR) count++;
            }
            msg.payload.count = (uint16_t)count;

            if (g_server.verbose > 2) get_now(&t1);

            uint16_t payload_size = (uint16_t)(sizeof(uint16_t) + count * sizeof(l2tcp_payload_config_t));

            msg.hdr.type = L2TCP_MSG_SLOW_POLL;
            msg.hdr.seq = hdr.seq;
            msg.hdr.len = payload_size;
            msg.hdr.reserved = 0;

            if (g_server.verbose > 1) printf("  -> SLOW POLL (%d slots, %u bytes)\n", count, payload_size);

            send_all(g_server.client_fd, &msg, sizeof(l2tcp_header_t) + payload_size);

            if (g_server.verbose > 2) {
                get_now(&t2);
                printf("  [DEBUG] SLOW_POLL: collect=%.2fms, send=%.2fms, total=%.2fms\n",
                       TIMESPEC_DIFF_MS(t0, t1), TIMESPEC_DIFF_MS(t1, t2), TIMESPEC_DIFF_MS(t0, t2));
            }
            break;
        }
        case L2TCP_MSG_CTDB_GET_CONFIG: {
            uint16_t slot = ((uint16_t*)buffer)[0];
            if (!is_slot_active((int)slot)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Slot not active");
            } else {
                l2tcp_msg_config_t resp;
                memset(&resp, 0, sizeof(resp));
                resp.hdr.type = L2TCP_MSG_CTDB_GET_CONFIG;
                resp.hdr.seq = hdr.seq;
                resp.hdr.len = sizeof(l2tcp_payload_config_t);
                resp.hdr.reserved = 0;

                l2tcp_payload_config_t payload;
                int last_err = read_slot_config(slot, &payload);
                resp.payload = payload;

                if (last_err != CTA_L2CB_NO_ERROR) {
                    send_error(hdr.seq, L2TCP_ERR_HARDWARE_ERROR, cta_l2cb_getErrorString(last_err));
                } else {
                    if (g_server.verbose > 1) printf("  -> CONFIG S%d\n", slot);
                    send_all(g_server.client_fd, &resp, sizeof(resp));
                }
            }
            break;
        }
        case L2TCP_MSG_L1SCALERS_POLL: {
            struct timespec t0, t1, t2;
            if (g_server.verbose > 2) get_now(&t0);

            static l2tcp_msg_l1scalers_poll_t msg;
            memset(&msg, 0, sizeof(msg));

            /* Slots whose readout fails are omitted (see note_slot_status) */
            int count = 0;
            for (int s = L2TCP_MIN_SLOT; s <= L2TCP_MAX_SLOT; s++) {
                if (!is_slot_active(s)) continue;
                int err = read_slot_l1scalers((uint16_t)s, &msg.payload.entries[count]);
                note_slot_status(&g_failed_slots_l1scalers, s, err, "L1 scaler");
                if (err == CTA_L2CB_NO_ERROR) count++;
            }
            msg.payload.count = (uint32_t)count;

            if (g_server.verbose > 2) get_now(&t1);

            uint16_t payload_size = (uint16_t)(sizeof(uint32_t) + count * sizeof(l2tcp_payload_l1scalers_t));

            msg.hdr.type = L2TCP_MSG_L1SCALERS_POLL;
            msg.hdr.seq = hdr.seq;
            msg.hdr.len = payload_size;
            msg.hdr.reserved = 0;

            if (g_server.verbose > 1) printf("  -> L1SCALERS POLL (%d slots, %u bytes)\n", count, payload_size);

            send_all(g_server.client_fd, &msg, sizeof(l2tcp_header_t) + payload_size);

            if (g_server.verbose > 2) {
                get_now(&t2);
                printf("  [DEBUG] L1SCALERS: collect=%.2fms, send=%.2fms, total=%.2fms\n",
                       TIMESPEC_DIFF_MS(t0, t1), TIMESPEC_DIFF_MS(t1, t2), TIMESPEC_DIFF_MS(t0, t2));
            }
            break;
        }
        case L2TCP_MSG_KEEPALIVE: {
            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_CLEAR_ARTIFACT: {
            l2tcp_payload_clear_artifact_t *p = (l2tcp_payload_clear_artifact_t *)buffer;
            if (p->id >= L2TCP_MAX_ARTIFACTS) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Invalid artifact ID");
            } else {
                artifact_clear(p->id);
                send_ack(hdr.seq, show_msg);
            }
            break;
        }
        case L2TCP_MSG_APPEND_ARTIFACT: {
            l2tcp_payload_append_artifact_t *p = (l2tcp_payload_append_artifact_t *)buffer;
            if (p->id >= L2TCP_MAX_ARTIFACTS) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Invalid artifact ID");
                break;
            }
            if (p->data_len > L2TCP_BLOCK_DATA_SIZE || hdr.len != (8 + p->data_len)) {
                send_error(hdr.seq, L2TCP_ERR_MALFORMED_PAYLOAD, "Data length mismatch");
                break;
            }
            artifact_block_t *b = artifact_alloc_block();
            if (!b) {
                send_error(hdr.seq, L2TCP_ERR_HARDWARE_ERROR, "Artifact block limit reached (4096 blocks)");
                break;
            }
            b->address = p->address;
            b->len = p->data_len;
            b->next = NULL;
            if (p->data_len > 0) {
                memcpy(b->data, p->data, p->data_len);
            }

            if (g_server.artifacts[p->id].tail) {
                g_server.artifacts[p->id].tail->next = b;
                g_server.artifacts[p->id].tail = b;
            } else {
                g_server.artifacts[p->id].head = b;
                g_server.artifacts[p->id].tail = b;
            }
            g_server.artifacts[p->id].total_bytes += p->data_len;
            g_server.artifacts[p->id].block_count++;

            /* Update CRC with block starting address (little-endian 4 bytes) followed by block data */
            uint8_t addr_bytes[4];
            addr_bytes[0] = (uint8_t)(b->address & 0xFF);
            addr_bytes[1] = (uint8_t)((b->address >> 8) & 0xFF);
            addr_bytes[2] = (uint8_t)((b->address >> 16) & 0xFF);
            addr_bytes[3] = (uint8_t)((b->address >> 24) & 0xFF);
            g_server.artifacts[p->id].crc = crc32_update(g_server.artifacts[p->id].crc, addr_bytes, sizeof(addr_bytes));
            if (p->data_len > 0) {
                g_server.artifacts[p->id].crc = crc32_update(g_server.artifacts[p->id].crc, b->data, b->len);
            }
            g_server.artifacts[p->id].is_valid = 0;

            send_ack(hdr.seq, show_msg);
            break;
        }
        case L2TCP_MSG_VERIFY_ARTIFACT: {
            l2tcp_payload_verify_artifact_t *p = (l2tcp_payload_verify_artifact_t *)buffer;
            if (p->id >= L2TCP_MAX_ARTIFACTS) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Invalid artifact ID");
                break;
            }
            if (g_server.artifacts[p->id].crc == p->crc) {
                g_server.artifacts[p->id].is_valid = 1;
                send_ack(hdr.seq, show_msg);
            } else {
                g_server.artifacts[p->id].is_valid = 0;
                char errmsg[64];
                snprintf(errmsg, sizeof(errmsg), "CRC mismatch: calc 0x%08x != exp 0x%08x",
                         g_server.artifacts[p->id].crc, p->crc);
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, errmsg);
            }
            break;
        }
        case L2TCP_MSG_GET_ARTIFACT_STATUS: {
            l2tcp_payload_clear_artifact_t *p = (l2tcp_payload_clear_artifact_t *)buffer;
            if (p->id >= L2TCP_MAX_ARTIFACTS) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Invalid artifact ID");
                break;
            }
            l2tcp_msg_artifact_status_t resp;
            resp.hdr.type = L2TCP_MSG_GET_ARTIFACT_STATUS;
            resp.hdr.seq = hdr.seq;
            resp.hdr.len = sizeof(l2tcp_payload_artifact_status_t);
            resp.hdr.reserved = 0;

            resp.payload.total_bytes = g_server.artifacts[p->id].total_bytes;
            resp.payload.crc = g_server.artifacts[p->id].crc;
            resp.payload.id = p->id;
            resp.payload.is_valid = g_server.artifacts[p->id].is_valid;

            if (g_server.verbose > 1) {
                printf("  -> ARTIFACT %d STATUS: size=%u, crc=0x%08x, valid=%d, blocks=%u\n",
                       p->id, resp.payload.total_bytes, resp.payload.crc, resp.payload.is_valid,
                       g_server.artifacts[p->id].block_count);
            }
            send_all(g_server.client_fd, &resp, sizeof(resp));
            break;
        }
        case L2TCP_MSG_FLASH_CTDB_FW: {
            l2tcp_payload_u16_t *p = (l2tcp_payload_u16_t *)buffer;
            if (!is_slot_active(p->value)) {
                send_error(hdr.seq, L2TCP_ERR_INVALID_PARAMETER, "Slot not active");
                break;
            }
            if (!g_server.artifacts[L2TCP_ARTIFACT_CTDB].is_valid) {
                send_error(hdr.seq, L2TCP_ERR_ARTIFACT_INVALID, "CTDB firmware artifact not verified");
                break;
            }
            /* Generic failure message stub as requested */
            send_error(hdr.seq, L2TCP_ERR_HARDWARE_ERROR, "Flashing CTDB firmware not yet implemented");
            break;
        }
        case L2TCP_MSG_FLASH_L2CB_FW: {
            if (!g_server.artifacts[L2TCP_ARTIFACT_L2CB].is_valid) {
                send_error(hdr.seq, L2TCP_ERR_ARTIFACT_INVALID, "L2CB firmware artifact not verified");
                break;
            }
            /* Generic failure message stub as requested */
            send_error(hdr.seq, L2TCP_ERR_HARDWARE_ERROR, "Flashing L2CB firmware not yet implemented");
            break;
        }
        default:
            send_error(hdr.seq, L2TCP_ERR_UNKNOWN_COMMAND, "Unknown command");
            break;
    }
}

/* --- Main Loop --- */

static volatile sig_atomic_t g_running = 1;

static void signal_handler(int sig) {
    (void)sig;
    g_running = 0;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [-p port] [-d ramp_ms] [-s device] [-c client_timeout_ms]\n"
        "          [-r recv_timeout_ms] [-t send_timeout_ms] [-v ...]\n", prog);
}

int main(int argc, char **argv) {
    /* Line-buffer stdout so log messages appear promptly when it is a pipe or
       file (e.g. under systemd) rather than a terminal. */
    setvbuf(stdout, NULL, _IOLBF, 0);

    g_server.ramp_delay_ms = 100;      /* Default: 100ms ramp delay */
    g_server.client_timeout_ms = 15000; /* Default: 15s client inactivity timeout */
    g_server.recv_timeout_ms = 10;      /* Default: 10ms recv timeout */
    g_server.send_timeout_ms = 1000;    /* Default: 1s send timeout */
    int port = L2TCP_PORT;
    const char *smc_device = NULL;

    int opt;
    while ((opt = getopt(argc, argv, "p:d:s:vc:r:t:")) != -1) {
        switch (opt) {
            case 'p': port = atoi(optarg); break;
            case 'd': g_server.ramp_delay_ms = atoi(optarg); break;
            case 's': smc_device = optarg; break;
            case 'v': g_server.verbose++; break;
            case 'c': g_server.client_timeout_ms = atoi(optarg); break;
            case 'r': g_server.recv_timeout_ms = atoi(optarg); break;
            case 't': g_server.send_timeout_ms = atoi(optarg); break;
            default: print_usage(argv[0]); return 1;
        }
    }

    /* Fail at startup if the hardware cannot be accessed, rather than when the
       first request touches it (the HAL exits on any access to an unopened bus). */
    if (!smc_device) smc_device = smc_default_device();
    if (smc_open(smc_device) != ERROR_NONE) {
        fprintf(stderr, "Cannot open SMC device '%s', exiting\n", smc_device);
        return 1;
    }

    g_server.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_server.listen_fd < 0) {
        perror("socket");
        smc_close();
        return 1;
    }
    int val = 1;
    setsockopt(g_server.listen_fd, SOL_SOCKET, SO_REUSEADDR, &val, sizeof(val));

    struct sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);
    
    if (bind(g_server.listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        smc_close();
        return 1;
    }
    if (listen(g_server.listen_fd, 1) < 0) {
        perror("listen");
        smc_close();
        return 1;
    }
    g_server.client_fd = -1;

    /* Setup signal handlers for graceful shutdown */
    struct sigaction sa;
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    /* Ignore SIGPIPE to handle client disconnects gracefully during send */
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, NULL);

    printf("L2TCP Server listening on port %d, ramp delay %d ms\n", port, g_server.ramp_delay_ms);

    if(g_server.verbose > 1) {
        printf("  [DEBUG] HAL CTDB SPI Timing: addressing=%u, readwrite=%u, timeout=%u\n", 
            g_ctdb_spi_timing.addressing_wait_iters,
            g_ctdb_spi_timing.readwrite_wait_iters,
            g_ctdb_spi_timing.timeout_iters);
    }

    while (g_running) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(g_server.listen_fd, &fds);
        int max_fd = g_server.listen_fd;
        
        if (g_server.client_fd != -1) {
            FD_SET(g_server.client_fd, &fds);
            if (g_server.client_fd > max_fd) max_fd = g_server.client_fd;
        }

        struct timeval tv = { 0, 10000 }; /* 10ms tick */
        int ret = select(max_fd + 1, &fds, NULL, NULL, &tv);

        if (ret < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (FD_ISSET(g_server.listen_fd, &fds)) {
            int new_fd = accept(g_server.listen_fd, NULL, NULL);
            if (new_fd < 0) {
                printf("accept failed: %s\n", strerror(errno));
            } else if (g_server.client_fd != -1) {
                printf("Rejecting second client\n");
                close(new_fd);
            } else {
                g_server.client_fd = new_fd;
                
                /* Set socket receive timeout */
                struct timeval tv;
                tv.tv_sec = g_server.recv_timeout_ms / 1000;
                tv.tv_usec = (g_server.recv_timeout_ms % 1000) * 1000;
                setsockopt(g_server.client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

                /* Set socket send timeout, so that a client which stops reading
                   cannot block the server (and any power ramp in progress):
                   send_all() closes the connection if a send times out. */
                tv.tv_sec = g_server.send_timeout_ms / 1000;
                tv.tv_usec = (g_server.send_timeout_ms % 1000) * 1000;
                setsockopt(g_server.client_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                
                /* Disable Nagle algorithm for low latency */
                int nodelay = 1;
                setsockopt(g_server.client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

                /* Reset configuration on new client connection */
                g_server.active_slots_mask = 0;
                memset(g_server.immutable_masks, 0, sizeof(g_server.immutable_masks));
                g_server.ramp.active = 0;
                g_server.is_negotiated = 0;
                g_failed_slots_monitor = 0;
                g_failed_slots_config = 0;
                g_failed_slots_l1scalers = 0;
                for (int i = 0; i < L2TCP_MAX_ARTIFACTS; i++) {
                    artifact_clear(i);
                }
                get_now(&g_server.last_activity_ts);
                printf("Client connected - configuration reset (inactivity timeout: %dms, recv timeout: %dms)\n",
                       g_server.client_timeout_ms, g_server.recv_timeout_ms);
            }
        }

        if (g_server.client_fd != -1) {
            /* Check for client inactivity timeout */
            struct timespec now;
            get_now(&now);
            
            long elapsed_ms = (now.tv_sec - g_server.last_activity_ts.tv_sec) * 1000 +
                             (now.tv_nsec - g_server.last_activity_ts.tv_nsec) / 1000000;
            
            if (elapsed_ms > g_server.client_timeout_ms) {
                printf("Client inactivity timeout (%ldms > %dms), closing connection\n",
                       elapsed_ms, g_server.client_timeout_ms);
                close_client_connection();
            } else if (FD_ISSET(g_server.client_fd, &fds)) {
                handle_request();
            }
        }

        process_ramp();
    }

    artifact_free_all_memory();
    smc_close();
    return 0;
}
