/*
 * l2trig_direct_client.c
 *
 * Command line interface to exercise the L2 Trigger HAL
 * Mirrors the Python l2trig_direct_client.py interface.
 *
 * Copyright 2026, Stephen Fegan <sfegan@llr.in2p3.fr>
 * Laboratoire Leprince-Ringuet, CNRS/IN2P3, Ecole Polytechnique, Institut Polytechnique de Paris
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>
#include <unistd.h>
#include <strings.h>
#include <ctype.h>
#include <time.h>

#include "l2trig_hal.h"
#include "smc.h"

static int g_in_debug_menu = 0;

struct named_reg {
    const char* name;
    uint16_t addr;
};

struct named_reg l2cb_regs[] = {
    {"CTRL", ADDR_CTA_L2CB_CTRL},
    {"STAT", ADDR_CTA_L2CB_STAT},
    {"SPAD", ADDR_CTA_L2CB_SPAD},
    {"SPTX", ADDR_CTA_L2CB_SPTX},
    {"SPRX", ADDR_CTA_L2CB_SPRX},
    {"TSTMP0", ADDR_CTA_L2CB_TSTMP0},
    {"TSTMP1", ADDR_CTA_L2CB_TSTMP1},
    {"TSTMP2", ADDR_CTA_L2CB_TSTMP2},
    {"TEST", ADDR_CTA_L2CB_TEST},
    {"L1SEL", ADDR_CTA_L2CB_L1SEL},
    {"L1MSK", ADDR_CTA_L2CB_L1MSK},
    {"L1DEL", ADDR_CTA_L2CB_L1DEL},
    {"MUTHR", ADDR_CTA_L2CB_MUTHR},
    {"MUDEL", ADDR_CTA_L2CB_MUDEL},
    {"L2DT",  ADDR_CTA_L2CB_L1DT},
    {"TIBEVCT", ADDR_CTA_L2CB_TIBEVCT},
    {"BSYMSKL", ADDR_CTA_L2CB_BSYMSKL},
    {"BSYMSKR", ADDR_CTA_L2CB_BSYMSKR},
    {"BSYSTATL", ADDR_CTA_L2CB_BSYSTATL},
    {"BSYSTATR", ADDR_CTA_L2CB_BSYSTATR},
    {"TIBCAMTCTL", ADDR_CTA_L2CB_TIBCAMTCTL},
    {"TIBCAMTCTH", ADDR_CTA_L2CB_TIBCAMTCTH},
    {"TIBEVENTCTL", ADDR_CTA_L2CB_TIBEVENTCTL},
    {"TIBEVENTCTH", ADDR_CTA_L2CB_TIBEVENTCTH},
    {"BUSY_TIMEOUT", ADDR_CTA_L2CB_BUSY_TIMEOUT},
    {"FREV",  ADDR_CTA_L2CB_FREV}
};

struct named_reg ctdb_regs[] = {
    {"PONF", ADDR_CTA_CTDB_PONF},
    {"CUR_00", BASE_CTA_CTDB_CUR + 0},
    {"CUR_01", BASE_CTA_CTDB_CUR + 1},
    {"CUR_02", BASE_CTA_CTDB_CUR + 2},
    {"CUR_03", BASE_CTA_CTDB_CUR + 3},
    {"CUR_04", BASE_CTA_CTDB_CUR + 4},
    {"CUR_05", BASE_CTA_CTDB_CUR + 5},
    {"CUR_06", BASE_CTA_CTDB_CUR + 6},
    {"CUR_07", BASE_CTA_CTDB_CUR + 7},
    {"CUR_08", BASE_CTA_CTDB_CUR + 8},
    {"CUR_09", BASE_CTA_CTDB_CUR + 9},
    {"CUR_10", BASE_CTA_CTDB_CUR + 10},
    {"CUR_11", BASE_CTA_CTDB_CUR + 11},
    {"CUR_12", BASE_CTA_CTDB_CUR + 12},
    {"CUR_13", BASE_CTA_CTDB_CUR + 13},
    {"CUR_14", BASE_CTA_CTDB_CUR + 14},
    {"CUR_15", BASE_CTA_CTDB_CUR + 15},
    {"CUR_MIN", ADDR_CTA_CTDB_CUR_MIN},
    {"CUR_MAX", ADDR_CTA_CTDB_CUR_MAX},
    {"OVER_CUR", ADDR_CTA_CTDB_OVER_CUR},
    {"UNDER_CUR", ADDR_CTA_CTDB_UNDER_CUR},
    {"CTRL", ADDR_CTA_CTDB_CTRL},
    {"STAT", ADDR_CTA_CTDB_STAT},
    {"PON_TIME", ADDR_CTA_CTDB_PON_TIME},
    {"POFF_TIME", ADDR_CTA_CTDB_POFF_TIME},
    {"ADC_SRATE", ADDR_CTA_CTDB_ADC_SRATE},
    {"DEBUG", ADDR_CTA_CTDB_DEBUG},
    {"FREV", ADDR_CTA_CTDB_FREV}
};

// ============================================================================
// Parsing Utilities
// ============================================================================

long parse_int(const char* s) {
    if (!s) return 0;
    return strtol(s, NULL, 0);
}

// Parse a trigger delay code, clipping values above the maximum.
// Returns 1 and sets *code on success, 0 (after printing an error) if invalid.
int parse_delay_code(const char* s, uint16_t* code) {
    long v = parse_int(s);
    if (v < 0) {
        printf("Invalid delay %ld: must be 0-%d\n", v, CTA_L2CB_L1DEL_MAX);
        return 0;
    }
    if (v > CTA_L2CB_L1DEL_MAX) {
        printf("Delay %ld exceeds maximum, clipped to %d (%.0f ps)\n",
               v, CTA_L2CB_L1DEL_MAX, CTA_L2CB_L1DEL_MAX * CTA_L2CB_L1DEL_STEP_PS);
        v = CTA_L2CB_L1DEL_MAX;
    }
    *code = (uint16_t)v;
    return 1;
}

int parse_bool(const char* s) {
    if (!s) return -1;
    if (strcasecmp(s, "on") == 0 || strcasecmp(s, "true") == 0 || 
        strcasecmp(s, "yes") == 0 || strcmp(s, "1") == 0) return 1;
    if (strcasecmp(s, "off") == 0 || strcasecmp(s, "false") == 0 || 
        strcasecmp(s, "no") == 0 || strcmp(s, "0") == 0) return 0;
    return -1;
}

const char* bool_to_str(int val) {
    return val ? "ON" : "OFF";
}

// ============================================================================
// Command Handlers
// ============================================================================

void print_debug_help() {
    printf("\nDebug Sub-Menu Commands:\n");
    printf("  timing [type] [args...] : Get or set HAL timing (ctdb, l1, ts)\n");
    printf("  pins <slot> [val]     : Get or set CTDB debug pins (SEL0..3)\n");
    printf("  ctdb_scan [repeat]    : Timed stability test of all named CTDB registers\n");
    printf("  ts_scan [repeat]      : Timed stability test of L2CB timestamp\n");
    printf("  delay_scan [repeat]   : Timed stability test of all trigger delays\n");
    printf("  delay_rw_scan [repeat]: Read-write stability test of all trigger delays\n");
    printf("  regdelay <reg> [rep]  : Register read performance test\n");
    printf("  set_delay_pattern     : Set a deterministic pattern to trigger delays\n");
    printf("  delay <loop> [repeat] : Delay calibration\n");
    printf("  help                  : Show this help message\n");
    printf("  exit                  : Return to main menu\n");
}

void handle_reg_delay_test(uint16_t addr, uint32_t repeat) {
    if (addr > 254 || (addr % 2) != 0) {
        printf("Error: Register address must be even and between 0 and 254.\n");
        return;
    }
    if (repeat < 1) repeat = 1;

    volatile uint16_t val;
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);

    for (uint32_t i = 0; i < repeat; i++) {
        val = IORD_16DIRECT(BASE_CTA_L2CB, addr);
    }
    (void)val;

    clock_gettime(CLOCK_MONOTONIC, &end);
    double elapsed = (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9;

    printf("\nRegister read test (addr 0x%02X) completed in %.6f seconds (%u iterations, %.3f us/read)\n",
           addr, elapsed, repeat, (elapsed * 1000000.0) / repeat);
}

void handle_delay_test(uint32_t loop_count, uint32_t repeat) {
    if (repeat < 1) repeat = 1;

    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);

    for (uint32_t i = 0; i < repeat; i++) {
        cta_l2cb_delay_cycles(loop_count);
    }

    clock_gettime(CLOCK_MONOTONIC, &end);
    double elapsed = (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9;

    printf("\nDelay test (%u cycles) completed in %.6f seconds (%u iterations, %.2f us/iter)\n",
           loop_count, elapsed, repeat, (elapsed * 1000000.0) / repeat);
}


void handle_ctdb_scan(int repeat) {
    if (repeat < 1) repeat = 1;
    int slots[] = CTA_L2CB_SLOT_LIST;
    int num_regs = sizeof(ctdb_regs)/sizeof(ctdb_regs[0]);
    
    // Tracking arrays
    uint16_t last_vals[CTA_L2CB_SLOT_COUNT][num_regs];
    uint32_t ndiff[CTA_L2CB_SLOT_COUNT][num_regs];
    uint32_t nerr[CTA_L2CB_SLOT_COUNT][num_regs];
    memset(ndiff, 0, sizeof(ndiff));
    memset(nerr, 0, sizeof(nerr));

    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);

    for (int r = 0; r < repeat; r++) {
        for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
            struct timespec ts0, ts1;
            if (repeat == 1) clock_gettime(CLOCK_MONOTONIC, &ts0);

            for (int i = 0; i < num_regs; i++) {
                uint16_t val;
                int err = cta_ctdb_getSlaveRegister(slots[s], ctdb_regs[i].addr, &val);
                if (err != CTA_L2CB_NO_ERROR) {
                    nerr[s][i]++;
                    val = 0xDEAD; // Mark error
                }
                
                if (r > 0) {
                    if (val != last_vals[s][i]) {
                        ndiff[s][i]++;
                    }
                }
                last_vals[s][i] = val;
            }

            if (repeat == 1) {
                clock_gettime(CLOCK_MONOTONIC, &ts1);
                printf("  Slot %02d: %.2fms\n", slots[s], 
                       ((double)ts1.tv_sec - ts0.tv_sec) * 1000.0 + (ts1.tv_nsec - ts0.tv_nsec) / 1e6);
            }
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &end);
    double elapsed = (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9;
    
    printf("\nScan test completed in %.6f seconds (%d iterations, %.2f ms/iter)\n", 
           elapsed, repeat, (elapsed * 1000.0) / repeat);

    if (repeat > 1) {
        printf("Stability check (difference counts per register/slot):\n");
        printf("                ");
        for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
            printf("  Slot%02d", slots[s]);
        }
        printf("\n");
        for(int i = 0; i < num_regs; i++) {
            printf("0x%02X %-10s:", ctdb_regs[i].addr, ctdb_regs[i].name);
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                printf("  %6u", ndiff[s][i]);
            }
            printf("\n");
        }

        uint32_t total_err = 0;
        for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
            for (int i = 0; i < num_regs; i++) total_err += nerr[s][i];
        }

        if (total_err > 0) {
            printf("\nTimeout check (error counts per register/slot):\n");
            printf("                ");
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                printf("  Slot%02d", slots[s]);
            }
            printf("\n");
            for(int i = 0; i < num_regs; i++) {
                printf("0x%02X %-10s:", ctdb_regs[i].addr, ctdb_regs[i].name);
                for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                    printf("  %6u", nerr[s][i]);
                }
                printf("\n");
            }
        }
    }
}

void handle_ts_scan(int repeat) {
    if (repeat < 1) repeat = 1;
    uint64_t last_ts = 0;
    uint32_t fail_count = 0;

    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);

    for (int i = 0; i < repeat; i++) {
        uint64_t ts = cta_l2cb_readTimestamp();
        if (i > 0 && ts == last_ts) {
            fail_count++;
        }
        last_ts = ts;
    }

    clock_gettime(CLOCK_MONOTONIC, &end);
    double elapsed = (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9;
    
    printf("\nTimestamp scan completed in %.6f seconds (%d iterations, %.2f us/iter)\n", 
           elapsed, repeat, (elapsed * 1000000.0) / repeat);

    if (repeat > 1) {
        printf("Update failures (timestamp equal to previous): %u\n", fail_count);
    }
}

void handle_delay_scan(int repeat) {
    if (repeat < 1) repeat = 1;
    int slots[] = CTA_L2CB_SLOT_LIST;
    
    // Tracking arrays
    uint16_t last_vals[CTA_L2CB_SLOT_COUNT][16];
    uint32_t ndiff[CTA_L2CB_SLOT_COUNT][16];
    uint32_t nerr[CTA_L2CB_SLOT_COUNT][16];
    memset(ndiff, 0, sizeof(ndiff));
    memset(nerr, 0, sizeof(nerr));

    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);

    for (int r = 0; r < repeat; r++) {
        for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
            for (int ch = 1; ch <= 15; ch++) {
                uint16_t val;
                int err = cta_l2cb_getL1TriggerDelay_err(slots[s], ch, &val);
                if (err != CTA_L2CB_NO_ERROR) {
                    nerr[s][ch]++;
                    val = 0xFFFF;
                }

                if (r > 0) {
                    if (val != last_vals[s][ch]) {
                        ndiff[s][ch]++;
                    }
                }
                last_vals[s][ch] = val;
            }
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &end);
    double elapsed = (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9;
    
    printf("\nDelay scan completed in %.6f seconds (%d iterations, %.2f ms/iter)\n", 
           elapsed, repeat, (elapsed * 1000.0) / repeat);

    if (repeat > 1) {
        printf("Stability check (difference counts per channel/slot):\n");
        printf("      ");
        for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
            printf("%5d", slots[s]);
        }
        printf("\n");
        for (int ch = 1; ch <= 15; ch++) {
            printf("Ch%02d:", ch);
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                printf("%5u", ndiff[s][ch]);
            }
            printf("\n");
        }

        uint32_t total_err = 0;
        for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
            for (int ch = 1; ch <= 15; ch++) total_err += nerr[s][ch];
        }

        if (total_err > 0) {
            printf("\nTimeout check (error counts per channel/slot):\n");
            printf("      ");
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                printf("%5d", slots[s]);
            }
            printf("\n");
            for (int ch = 1; ch <= 15; ch++) {
                printf("Ch%02d:", ch);
                for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                    printf("%5u", nerr[s][ch]);
                }
                printf("\n");
            }
        }
    }
}

void handle_set_delay_pattern() {
    int slots[] = CTA_L2CB_SLOT_LIST;
    for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
        for (int ch = 1; ch <= 15; ch++) {
            uint16_t val = 15 * (slots[s] - 1) + ch;
            cta_l2cb_setL1TriggerDelay(slots[s], ch, val);
        }
    }
    printf("Delay pattern set: 15*(slot-1)+channel\n");
}

void handle_delay_rw_scan(int repeat) {
    if (repeat < 1) repeat = 1;
    int slots[] = CTA_L2CB_SLOT_LIST;
    
    uint32_t nerr[CTA_L2CB_SLOT_COUNT][16];
    uint32_t ntimeout[CTA_L2CB_SLOT_COUNT][16];
    memset(nerr, 0, sizeof(nerr));
    memset(ntimeout, 0, sizeof(ntimeout));

    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);

    for (int r = 0; r < repeat; r++) {
        // Write phase
        for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
            for (int ch = 1; ch <= 15; ch++) {
                uint16_t val_write = ((slots[s]-1) + ch + r) & 0x7F;
                int err = cta_l2cb_setL1TriggerDelay(slots[s], ch, val_write);
                if (err != CTA_L2CB_NO_ERROR) {
                    ntimeout[s][ch]++;
                }
            }
        }
        // Read phase
        for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
            for (int ch = 1; ch <= 15; ch++) {
                uint16_t val_write = ((slots[s]-1) + ch + r) & 0x7F;
                uint16_t val_read;
                int err = cta_l2cb_getL1TriggerDelay_err(slots[s], ch, &val_read);
                if (err != CTA_L2CB_NO_ERROR) {
                    ntimeout[s][ch]++;
                } else if (val_read != val_write) {
                    nerr[s][ch]++;
                }
            }
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &end);
    double elapsed = (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9;
    
    printf("\nDelay read-write scan completed in %.6f seconds (%d iterations, %.2f ms/iter)\n", 
           elapsed, repeat, (elapsed * 1000.0) / repeat);

    printf("Read-back error counts per channel/slot:\n");
    printf("      ");
    for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
        printf("%5d", slots[s]);
    }
    printf("\n");
    for (int ch = 1; ch <= 15; ch++) {
        printf("Ch%02d:", ch);
        for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
            printf("%5u", nerr[s][ch]);
        }
        printf("\n");
    }

    uint32_t total_timeout = 0;
    for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
        for (int ch = 1; ch <= 15; ch++) total_timeout += ntimeout[s][ch];
    }

    if (total_timeout > 0) {
        printf("\nTimeout check (error counts per channel/slot):\n");
        printf("      ");
        for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
            printf("%5d", slots[s]);
        }
        printf("\n");
        for (int ch = 1; ch <= 15; ch++) {
            printf("Ch%02d:", ch);
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                printf("%5u", ntimeout[s][ch]);
            }
            printf("\n");
        }
    }
}

void print_help() {
    if (g_in_debug_menu) {
        print_debug_help();
        return;
    }
    printf("\nAvailable Commands:\n");
    printf("  l2cb_fw               : Get L2CB firmware revision\n");
    printf("  ts                    : Get L2CB timestamp\n");
    printf("  state                 : Get L2CB control state\n");
    printf("  stat                  : Get L2CB status register (clock, PPS, BUSY timeout)\n");
    printf("  clocksrc <tib|local>  : Select clock/PPS source (local = QOSC2 test mode)\n");
    printf("  backloop <on|off>     : Set L1A back-loop from trigger-up (test mode)\n");
    printf("  busyseq <on|off>      : Set L1A / FEB-BUSY sequence enabled\n");
    printf("  busytimeout [us]      : Get or set BUSY timeout (1us/step, 0-255)\n");
    printf("  clearbusyto           : Clear the sticky BUSY timeout flag\n");
    printf("  mcf <on|off>          : Set MCF enabled\n");
    printf("  glitch <on|off>       : Set busy glitch filter enabled\n");
    printf("  tibblock <on|off>     : Set TIB trigger busy block enabled\n");
    printf("  tib_count             : Get TIB event count\n");
    printf("  tib_reset             : Reset TIB event count\n");
    printf("  l1scalers_start       : Start all L1 counters\n");
    printf("  l1scalers_stop        : Stop all L1 counters\n");
    printf("  l1scalers <slot> [ch] : Get L1 counters for slot (ch 0=L1A, 1-15=L1)\n");
    printf("  alll1scalers          : Get L1 counters for all slots\n");
    printf("  busy_mask [mask]      : Get or set unified 32-bit busy mask\n");
    printf("  busy_slot <s.> <o/f>: Set busy mask for specific slot\n");
    printf("  busy_stuck            : Get unified 32-bit busy stuck status\n");
    printf("  mcfthr [val]          : Get or set MCF threshold (L1 counts)\n");
    printf("  mcfdel [val]          : Get or set MCF delay (20ns/step, 0-7, v14+)\n");
    printf("  deadtime [val]        : Get or set L1 deadtime (5ns/step)\n");
    printf("  trigmask <slot> [mask]: Get or set trigger mask (bit 0 masked)\n");
    printf("  trig <slot> <ch> [on/off]: Get or set trigger for channel\n");
    printf("  alltrig [on|off]      : Set all or show matrix of trigger masks\n");
    printf("  delay <slot> <ch> [v] : Get or set trigger delay (32.64ps/step, 0-151)\n");
    printf("  alldelay [val]        : Set all or show matrix of trigger delays\n");
    printf("  powermask <slot> [msk]: Get or set power mask (bit 0 masked)\n");
    printf("  power <slot> <ch> [o/f]: Get or set power for channel\n");
    printf("  allpower [on|off]     : Set all or show matrix of power channels\n");
    printf("  curmax <slot> [val]   : Get or set max current limit (0.485mA/step)\n");
    printf("  allcurmax [val]       : Set all or show matrix of max current limits\n");
    printf("  curmin <slot> [val]   : Get or set min current limit (0.485mA/step)\n");
    printf("  allcurmin [val]       : Set all or show matrix of min current limits\n");
    printf("  cur <slot> <ch>       : Get channel current (code & mA)\n");
    printf("  under <slot>          : Get under-current error mask\n");
    printf("  over <slot>           : Get over-current error mask\n");
    printf("  ctdb_fw <slot>        : Get CTDB firmware revision\n");
    printf("  reg <addr> [val]      : Read or write L2CB register\n");
    printf("  regscan [all]         : Scan and print named (or all) L2CB registers\n");
    printf("  sreg <slot> <addr> [v]: Read or write slave register\n");
    printf("  sregscan <slot> [all] : Scan and print named (or all) CTDB slave registers from one slot\n");
    printf("  allsregscan [all]     : Scan and print named (or all) CTDB slave registers from all slots\n");
    printf("  help                  : Show this help message\n");
    printf("  exit/quit             : Exit client\n");
    printf("\nNote: Values can be decimal or hex (0x...). Booleans: on/off, true/false, 1/0, yes/no.\n");
}

void process_line(char* line) {
    // Strip comments
    char* comment = strchr(line, '#');
    if (comment) *comment = '\0';

    // Tokenize
    char* tokens[10];
    int n = 0;
    char* token = strtok(line, " \t\n\r");
    while (token && n < 10) {
        tokens[n++] = token;
        token = strtok(NULL, " \t\n\r");
    }

    if (n == 0) return;

    char* cmd = tokens[0];

    // Debug Sub-Menu Logic
    if (g_in_debug_menu) {
        if (strcmp(cmd, "timing") == 0) {
            if (n < 2) {
                printf("HAL Timing (iters):\n");
                printf("  CTDB:  addressing=%u, readwrite=%u, timeout=%u\n", 
                       g_ctdb_spi_timing.addressing_wait_iters, 
                       g_ctdb_spi_timing.readwrite_wait_iters, 
                       g_ctdb_spi_timing.timeout_iters);
                printf("  L1:    addressing=%u, busy_timeout=%u us\n", 
                       g_l1_timing.addressing_wait_iters, 
                       g_l1_timing.busy_timeout_us);
                printf("  TS:    edge=%u, latch=%u, unchanged=%u\n", 
                       g_timestamp_timing.edge_delay_iters, 
                       g_timestamp_timing.latch_delay_iters,
                       g_timestamp_timing.unchanged_iters);
            } else {
                const char* type = tokens[1];
                if (strcmp(type, "ctdb") == 0) {
                    if (n < 5) printf("Usage: timing ctdb <addressing> <readwrite> <timeout>\n");
                    else {
                        g_ctdb_spi_timing.addressing_wait_iters = parse_int(tokens[2]);
                        g_ctdb_spi_timing.readwrite_wait_iters = parse_int(tokens[3]);
                        g_ctdb_spi_timing.timeout_iters = parse_int(tokens[4]);
                    }
                } else if (strcmp(type, "l1") == 0 || strcmp(type, "delay") == 0) {
                    if (n < 4) printf("Usage: timing l1 <addressing> <busy_timeout_us>\n");
                    else {
                        g_l1_timing.addressing_wait_iters = parse_int(tokens[2]);
                        g_l1_timing.busy_timeout_us = parse_int(tokens[3]);
                    }
                } else if (strcmp(type, "ts") == 0) {
                    if (n < 4) printf("Usage: timing ts <edge> <latch> [unchanged]\n");
                    else {
                        g_timestamp_timing.edge_delay_iters = parse_int(tokens[2]);
                        g_timestamp_timing.latch_delay_iters = parse_int(tokens[3]);
                        if (n > 4) g_timestamp_timing.unchanged_iters = parse_int(tokens[4]);
                    }
                } else {
                    printf("Unknown timing type: %s (use ctdb, l1, or ts)\n", type);
                }
            }
        } else if (strcmp(cmd, "pins") == 0) {
            if (n < 2) printf("Usage: pins <slot> [val]\n");
            else {
                int slot = parse_int(tokens[1]);
                if (n > 2) cta_ctdb_setDebugPins(slot, parse_int(tokens[2]));
                else {
                    uint16_t val;
                    cta_ctdb_getDebugPins(slot, &val);
                    printf("Slot %d Debug Pins: 0x%04X\n", slot, val);
                }
            }
        } else if (strcmp(cmd, "ctdb_scan") == 0) {
            handle_ctdb_scan(n > 1 ? parse_int(tokens[1]) : 1);
        } else if (strcmp(cmd, "ts_scan") == 0) {
            handle_ts_scan(n > 1 ? parse_int(tokens[1]) : 1);
        } else if (strcmp(cmd, "delay_scan") == 0) {
            handle_delay_scan(n > 1 ? parse_int(tokens[1]) : 1);
        } else if (strcmp(cmd, "delay_rw_scan") == 0) {
            handle_delay_rw_scan(n > 1 ? parse_int(tokens[1]) : 1);
        } else if (strcmp(cmd, "regdelay") == 0) {
            if (n < 2) printf("Usage: regdelay <reg_addr> [repeat]\n");
            else handle_reg_delay_test(parse_int(tokens[1]), n > 2 ? parse_int(tokens[2]) : 1000);
        } else if (strcmp(cmd, "set_delay_pattern") == 0) {
            handle_set_delay_pattern();
        } else if (strcmp(cmd, "delay") == 0) {
            if (n < 2) printf("Usage: delay <loop_count> [repeat]\n");
            else handle_delay_test(parse_int(tokens[1]), n > 2 ? parse_int(tokens[2]) : 1);
        } else if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
            print_debug_help();
        } else if (strcmp(cmd, "exit") == 0) {
            g_in_debug_menu = 0;
            printf("Returning to main menu.\n");
        } else {
            printf("Unknown debug command: %s. Type 'help' for available debug commands.\n", cmd);
        }
        return;
    }

    if (strcmp(cmd, "l2cb_fw") == 0) {
        printf("L2CB Firmware Revision: 0x%04X\n", cta_l2cb_getFirmwareRevision());
    } else if (strcmp(cmd, "ts") == 0) {
        printf("L2CB Timestamp: %" PRIu64 "\n", cta_l2cb_readTimestamp());
    } else if (strcmp(cmd, "state") == 0) {
        uint16_t mcf, glitch, tib;
        cta_l2cb_getControlState(&mcf, &glitch, &tib);
        printf("MCF Enabled: %s\n", bool_to_str(mcf));
        printf("Busy Glitch Filter Enabled: %s\n", bool_to_str(glitch));
        printf("TIB Trigger Busy Block Enabled: %s\n", bool_to_str(tib));
        uint16_t ctrl = cta_l2cb_getControlRegister();
        printf("Clock Source: %s\n", testBitVal16(ctrl, BIT_CTA_L2CB_CTRL_CLOCK_SOURCE_LOCAL) ? "LOCAL (QOSC2, test mode)" : "TIB");
        printf("L1A Back-loop Enabled: %s\n", bool_to_str(testBitVal16(ctrl, BIT_CTA_L2CB_CTRL_L1A_BACKLOOP)));
        printf("L1A Busy Sequence Enabled: %s\n", bool_to_str(testBitVal16(ctrl, BIT_CTA_L2CB_CTRL_L1A_BUSY_SEQUENCE)));
        printf("BUSY Timeout: %u us\n", cta_l2cb_getBusyTimeout());
    } else if (strcmp(cmd, "stat") == 0) {
        uint16_t st = cta_l2cb_getStatusRegister();
        printf("L2CB STAT: 0x%04X\n", st);
        printf("  TIB Busy Stuck:          %s\n", bool_to_str(testBitVal16(st, BIT_CTA_L2CB_STAT_TIB_BUSY_STUCK)));
        printf("  TIB Spare 0:             %s\n", bool_to_str(testBitVal16(st, BIT_CTA_L2CB_STAT_TIB_SPARE0)));
        printf("  Clock Aligned to PPS:    %s\n", bool_to_str(testBitVal16(st, BIT_CTA_L2CB_STAT_CLK_PPS_ALIGNED)));
        printf("  PPS Phase Error:         %s\n", bool_to_str(testBitVal16(st, BIT_CTA_L2CB_STAT_PPS_PHASE_ERROR)));
        printf("  Clock Outputs Running:   %s\n", bool_to_str(testBitVal16(st, BIT_CTA_L2CB_STAT_CLK_OUTPUTS_RUNNING)));
        printf("  TIB Clock PLL Locked:    %s\n", bool_to_str(testBitVal16(st, BIT_CTA_L2CB_STAT_TIB_CLK_LOCKED)));
        printf("  Active Clock Source:     %s\n", testBitVal16(st, BIT_CTA_L2CB_STAT_CLOCK_SOURCE_LOCAL) ? "LOCAL (QOSC2)" : "TIB");
        printf("  Clock Lock Lost (>200ms): %s\n", bool_to_str(testBitVal16(st, BIT_CTA_L2CB_STAT_CLK_LOCK_LOST)));
        printf("  BUSY Timeout Error:      %s\n", bool_to_str(testBitVal16(st, BIT_CTA_L2CB_STAT_BUSY_TIMEOUT)));
    } else if (strcmp(cmd, "clocksrc") == 0) {
        if (n < 2 || (strcasecmp(tokens[1], "tib") != 0 && strcasecmp(tokens[1], "local") != 0))
            printf("Usage: clocksrc <tib|local>\n");
        else {
            int local = strcasecmp(tokens[1], "local") == 0;
            cta_l2cb_setClockSourceLocal(local);
            printf("Clock source set to %s; CTDB clock/PPS muted until relocked (up to ~1.1 s)\n", local ? "LOCAL" : "TIB");
        }
    } else if (strcmp(cmd, "backloop") == 0) {
        int b = n < 2 ? -1 : parse_bool(tokens[1]);
        if (b < 0) printf("Usage: backloop <on|off>\n");
        else cta_l2cb_setL1ABackloopEnabled(b);
    } else if (strcmp(cmd, "busyseq") == 0) {
        int b = n < 2 ? -1 : parse_bool(tokens[1]);
        if (b < 0) printf("Usage: busyseq <on|off>\n");
        else cta_l2cb_setL1ABusySequenceEnabled(b);
    } else if (strcmp(cmd, "busytimeout") == 0) {
        if (n > 1) {
            long v = parse_int(tokens[1]);
            if (v < 0) printf("Invalid BUSY timeout %ld: must be 0-%d\n", v, CTA_L2CB_BUSY_TIMEOUT_MAX);
            else {
                if (v > CTA_L2CB_BUSY_TIMEOUT_MAX) {
                    printf("BUSY timeout %ld exceeds maximum, clipped to %d us\n", v, CTA_L2CB_BUSY_TIMEOUT_MAX);
                    v = CTA_L2CB_BUSY_TIMEOUT_MAX;
                }
                cta_l2cb_setBusyTimeout((uint16_t)v);
            }
        } else printf("BUSY Timeout: %u us\n", cta_l2cb_getBusyTimeout());
    } else if (strcmp(cmd, "clearbusyto") == 0) {
        cta_l2cb_clearBusyTimeoutError();
    } else if (strcmp(cmd, "mcf") == 0) {
        if (n < 2) printf("Usage: mcf <on|off>\n");
        else cta_l2cb_setMCFEnabled(parse_bool(tokens[1]));
    } else if (strcmp(cmd, "glitch") == 0) {
        if (n < 2) printf("Usage: glitch <on|off>\n");
        else cta_l2cb_setBusyGlitchFilterEnabled(parse_bool(tokens[1]));
    } else if (strcmp(cmd, "tibblock") == 0) {
        if (n < 2) printf("Usage: tibblock <on|off>\n");
        else cta_l2cb_setTIBTriggerBusyBlockEnabled(parse_bool(tokens[1]));
    } else if (strcmp(cmd, "tib_count") == 0) {
        printf("TIB Camera Input Count:  %u\n", cta_l2cb_getTIBCameraInputCount());
        printf("TIB Event Output Count:  %u\n", cta_l2cb_getTIBEventOutputCount());
    } else if (strcmp(cmd, "tib_reset") == 0) {
        cta_l2cb_resetTIBCounters();
        printf("TIB Counters reset.\n");
    } else if (strcmp(cmd, "l1scalers_start") == 0) {
        cta_ctdb_startAllL1Counters();
        printf("L1 counters started.\n");
    } else if (strcmp(cmd, "l1scalers_stop") == 0) {
        cta_ctdb_stopAllL1Counters();
        printf("L1 counters stopped.\n");
    } else if (strcmp(cmd, "l1scalers") == 0) {
        if (n < 2) {
            printf("Usage: l1scalers <slot> [ch]\n");
        } else {
            int slot = parse_int(tokens[1]);
            if (n > 2) {
                int ch = parse_int(tokens[2]);
                uint32_t val;
                int err = cta_ctdb_readL1Counter(slot, ch, &val);
                if (err == CTA_L2CB_NO_ERROR) {
                    if (ch == 0) {
                        printf("Slot %d L1A Counter: %u\n", slot, val);
                    } else {
                        printf("Slot %d Ch %d L1 Counter: %u\n", slot, ch, val);
                    }
                } else {
                    printf("Slot %d Ch %d L1 Counter: XXXX (Error: %s)\n", slot, ch, cta_l2cb_getErrorString(err));
                }
            } else {
                uint32_t l1a;
                int err = cta_ctdb_readL1Counter(slot, 0, &l1a);
                if (err == CTA_L2CB_NO_ERROR) {
                    printf("Slot %d L1A Counter: %u\n", slot, l1a);
                } else {
                    printf("Slot %d L1A Counter: XXXX (Error: %s)\n", slot, cta_l2cb_getErrorString(err));
                }
                for (int ch = 1; ch <= 15; ch++) {
                    uint32_t val;
                    err = cta_ctdb_readL1Counter(slot, ch, &val);
                    if (err == CTA_L2CB_NO_ERROR) {
                        printf("  Ch %02d: %u\n", ch, val);
                    } else {
                        printf("  Ch %02d: XXXX\n", ch);
                    }
                }
            }
        }
    } else if (strcmp(cmd, "alll1scalers") == 0) {
        int slots[] = CTA_L2CB_SLOT_LIST;
        printf("Slot: ");
        for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) printf("   S%02d   ", slots[s]);
        printf("\n");
        
        printf("L1A:  ");
        for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
            uint32_t val;
            if (cta_ctdb_readL1Counter(slots[s], 0, &val) == CTA_L2CB_NO_ERROR) {
                printf(" %8u", val);
            } else {
                printf("     XXXX");
            }
        }
        printf("\n");
        
        for (int ch = 1; ch <= 15; ch++) {
            printf("Ch%02d: ", ch);
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                uint32_t val;
                if (cta_ctdb_readL1Counter(slots[s], ch, &val) == CTA_L2CB_NO_ERROR) {
                    printf(" %8u", val);
                } else {
                    printf("     XXXX");
                }
            }
            printf("\n");
        }
    } else if (strcmp(cmd, "busy_mask") == 0) {
        if (n > 1) {
            cta_l2cb_setBusyEnableMask(parse_int(tokens[1]));
        } else {
            uint32_t mask = cta_l2cb_getBusyEnableMask();
            printf("Busy Mask: 0x%08X (Slots: ", mask);
            int first = 1;
            for (int s = 1; s <= 21; s++) {
                if (mask & (1U << s)) {
                    printf("%s%d", first ? "" : ",", s);
                    first = 0;
                }
            }
            if (first) printf("none");
            printf(")\n");
        }
    } else if (strcmp(cmd, "busy_slot") == 0) {
        if (n < 3) printf("Usage: busy_slot <slot> <on|off>\n");
        else {
            int slot = parse_int(tokens[1]);
            int on = parse_bool(tokens[2]);
            cta_l2cb_setBusyEnableSlot(slot, on);
        }
    } else if (strcmp(cmd, "busy_stuck") == 0) {
        uint32_t stuck = cta_l2cb_getBusyStuck();
        printf("Busy Stuck Status: 0x%08X (Slots: ", stuck);
        int first = 1;
        for (int s = 1; s <= 21; s++) {
            if (stuck & (1U << s)) {
                printf("%s%d", first ? "" : ",", s);
                first = 0;
            }
        }
        if (first) printf("none");
        printf(")\n");
    } else if (strcmp(cmd, "mcfthr") == 0) {
        if (n > 1) cta_l2cb_setMCFThreshold(parse_int(tokens[1]));
        else printf("MCF Threshold: %u (L1 counts)\n", cta_l2cb_getMCFThreshold());
    } else if (strcmp(cmd, "mcfdel") == 0) {
        if (n > 1) {
            long v = parse_int(tokens[1]);
            if (v < 0) printf("Invalid MCF delay %ld: must be 0-%d\n", v, CTA_L2CB_MUDEL_MAX);
            else {
                if (v > CTA_L2CB_MUDEL_MAX) {
                    printf("MCF delay %ld exceeds maximum, clipped to %d (%.0f ns)\n",
                           v, CTA_L2CB_MUDEL_MAX, CTA_L2CB_MUDEL_MAX * CTA_L2CB_MUDEL_STEP_NS);
                    v = CTA_L2CB_MUDEL_MAX;
                }
                cta_l2cb_setMCFDelay((uint16_t)v);
            }
        } else {
            uint16_t val = cta_l2cb_getMCFDelay();
            printf("MCF Delay: %u (%.0f ns)\n", val, val * CTA_L2CB_MUDEL_STEP_NS);
        }
    } else if (strcmp(cmd, "deadtime") == 0) {
        if (n > 1) cta_l2cb_setL1Deadtime(parse_int(tokens[1]));
        else {
            uint16_t val = cta_l2cb_getL1Deadtime();
            printf("L1 Deadtime: %u (%.1f ns)\n", val, val * 5.0);
        }
    } else if (strcmp(cmd, "trigmask") == 0) {
        if (n < 2) printf("Usage: trigmask <slot> [mask]\n");
        else {
            int slot = parse_int(tokens[1]);
            if (n > 2) cta_l2cb_setL1TriggerEnabled(slot, parse_int(tokens[2]) & 0xFFFE);
            else printf("Slot %d Trigger Mask: 0x%04X\n", slot, cta_l2cb_getL1TriggerEnabled(slot));
        }
    } else if (strcmp(cmd, "trig") == 0) {
        if (n < 3) printf("Usage: trig <slot> <ch> [on|off]\n");
        else {
            int slot = parse_int(tokens[1]);
            int ch = parse_int(tokens[2]);
            if (n > 3) cta_l2cb_setL1TriggerChannelEnabled(slot, ch, parse_bool(tokens[3]));
            else printf("Slot %d Ch %d Trigger: %s\n", slot, ch, bool_to_str(cta_l2cb_getL1TriggerChannelEnabled(slot, ch)));
        }
    } else if (strcmp(cmd, "alltrig") == 0) {
        if (n < 2) {
            int slots[] = CTA_L2CB_SLOT_LIST;
            printf("     ");
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) printf(" S%02d", slots[s]);
            printf("\n");
            for (int ch = 1; ch <= 15; ch++) {
                printf("Ch%02d:", ch);
                for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                    int on = cta_l2cb_getL1TriggerChannelEnabled(slots[s], ch);
                    printf("%4s", on ? "ON" : ".");
                }
                printf("\n");
            }
        } else {
            int on = parse_bool(tokens[1]);
            uint16_t mask = on ? 0xFFFE : 0x0000;
            int slots[] = CTA_L2CB_SLOT_LIST;
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) cta_l2cb_setL1TriggerEnabled(slots[s], mask);
        }
    } else if (strcmp(cmd, "delay") == 0) {
        if (n < 3) printf("Usage: delay <slot> <ch> [val]\n");
        else {
            int slot = parse_int(tokens[1]);
            int ch = parse_int(tokens[2]);
            if (n > 3) {
                uint16_t code;
                if (parse_delay_code(tokens[3], &code)) {
                    int err = cta_l2cb_setL1TriggerDelay(slot, ch, code);
                    if (err != CTA_L2CB_NO_ERROR) printf("Error setting delay: %s\n", cta_l2cb_getErrorString(err));
                }
            } else {
                uint16_t val;
                int err = cta_l2cb_getL1TriggerDelay_err(slot, ch, &val);
                if (err == CTA_L2CB_NO_ERROR) {
                    printf("Slot %d Ch %d Delay: %u (%.0f ps)\n", slot, ch, val, val * CTA_L2CB_L1DEL_STEP_PS);
                } else {
                    printf("Slot %d Ch %d Delay: XXXX\n", slot, ch);
                }
            }
        }
    } else if (strcmp(cmd, "alldelay") == 0) {
        if (n < 2) {
            int slots[] = CTA_L2CB_SLOT_LIST;
            printf("     ");
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) printf("  S%02d", slots[s]);
            printf("\n");
            for (int ch = 1; ch <= 15; ch++) {
                printf("Ch%02d:", ch);
                for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                    uint16_t val;
                    if (cta_l2cb_getL1TriggerDelay_err(slots[s], ch, &val) == CTA_L2CB_NO_ERROR) {
                        printf("%5u", val);
                    } else {
                        printf(" XXXX");
                    }
                }
                printf("\n");
            }
        } else {
            uint16_t code;
            if (parse_delay_code(tokens[1], &code)) {
                int slots[] = CTA_L2CB_SLOT_LIST;
                for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                    for (int ch = 1; ch <= 15; ch++) cta_l2cb_setL1TriggerDelay(slots[s], ch, code);
                }
            }
        }
    } else if (strcmp(cmd, "powermask") == 0) {
        if (n < 2) printf("Usage: powermask <slot> [mask]\n");
        else {
            int slot = parse_int(tokens[1]);
            if (n > 2) cta_ctdb_setPowerEnabled(slot, parse_int(tokens[2]) & 0xFFFE);
            else {
                uint16_t val;
                if (cta_ctdb_getPowerEnabled(slot, &val) == CTA_L2CB_NO_ERROR) {
                    printf("Slot %d Power Mask: 0x%04X\n", slot, val);
                } else {
                    printf("Slot %d Power Mask: 0xXXXX\n", slot);
                }
            }
        }
    } else if (strcmp(cmd, "power") == 0) {
        if (n < 3) printf("Usage: power <slot> <ch> [on|off]\n");
        else {
            int slot = parse_int(tokens[1]);
            int ch = parse_int(tokens[2]);
            if (n > 3) cta_ctdb_setPowerChannelEnabled(slot, ch, parse_bool(tokens[3]));
            else {
                int on;
                if (cta_ctdb_getPowerChannelEnabled(slot, ch, &on) == CTA_L2CB_NO_ERROR) {
                    printf("Slot %d Ch %d Power: %s\n", slot, ch, bool_to_str(on));
                } else {
                    printf("Slot %d Ch %d Power: XXXX\n", slot, ch);
                }
            }
        }
    } else if (strcmp(cmd, "allpower") == 0) {
        if (n < 2) {
            int slots[] = CTA_L2CB_SLOT_LIST;
            printf("     ");
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) printf(" S%02d", slots[s]);
            printf("\n");
            for (int ch = 1; ch <= 15; ch++) {
                printf("Ch%02d:", ch);
                for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                    int on;
                    if (cta_ctdb_getPowerChannelEnabled(slots[s], ch, &on) == CTA_L2CB_NO_ERROR) {
                        printf("%4s", on ? "ON" : ".");
                    } else {
                        printf("XXXX");
                    }
                }
                printf("\n");
            }
        } else {
            cta_ctdb_setPowerEnabledToAll(parse_bool(tokens[1]));
        }
    } else if (strcmp(cmd, "curmax") == 0) {
        if (n < 2) printf("Usage: curmax <slot> [val]\n");
        else {
            int slot = parse_int(tokens[1]);
            if (n > 2) cta_ctdb_setPowerCurrentMax(slot, parse_int(tokens[2]));
            else {
                uint16_t val;
                if (cta_ctdb_getPowerCurrentMax(slot, &val) == CTA_L2CB_NO_ERROR) {
                    printf("Slot %d Max Current Limit: %u (%.2f mA)\n", slot, val, val * 0.485);
                } else {
                    printf("Slot %d Max Current Limit: XXXX\n", slot);
                }
            }
        }
    } else if (strcmp(cmd, "allcurmax") == 0) {
        if (n < 2) {
            int slots[] = CTA_L2CB_SLOT_LIST;
            printf("Slot: ");
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) printf("%5d", slots[s]);
            printf("\nVal:  ");
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                uint16_t val;
                if (cta_ctdb_getPowerCurrentMax(slots[s], &val) == CTA_L2CB_NO_ERROR) {
                    printf("%5u", val);
                } else {
                    printf(" XXXX");
                }
            }
            printf("\n");
        } else {
            int val = parse_int(tokens[1]);
            int slots[] = CTA_L2CB_SLOT_LIST;
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) cta_ctdb_setPowerCurrentMax(slots[s], val);
        }
    } else if (strcmp(cmd, "curmin") == 0) {
        if (n < 2) printf("Usage: curmin <slot> [val]\n");
        else {
            int slot = parse_int(tokens[1]);
            if (n > 2) cta_ctdb_setPowerCurrentMin(slot, parse_int(tokens[2]));
            else {
                uint16_t val;
                if (cta_ctdb_getPowerCurrentMin(slot, &val) == CTA_L2CB_NO_ERROR) {
                    printf("Slot %d Min Current Limit: %u (%.2f mA)\n", slot, val, val * 0.485);
                } else {
                    printf("Slot %d Min Current Limit: XXXX\n", slot);
                }
            }
        }
    } else if (strcmp(cmd, "allcurmin") == 0) {
        if (n < 2) {
            int slots[] = CTA_L2CB_SLOT_LIST;
            printf("Slot: ");
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) printf("%5d", slots[s]);
            printf("\nVal:  ");
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) {
                uint16_t val;
                if (cta_ctdb_getPowerCurrentMin(slots[s], &val) == CTA_L2CB_NO_ERROR) {
                    printf("%5u", val);
                } else {
                    printf(" XXXX");
                }
            }
            printf("\n");
        } else {
            int val = parse_int(tokens[1]);
            int slots[] = CTA_L2CB_SLOT_LIST;
            for (int s = 0; s < CTA_L2CB_SLOT_COUNT; s++) cta_ctdb_setPowerCurrentMin(slots[s], val);
        }
    } else if (strcmp(cmd, "cur") == 0) {
        if (n < 3) printf("Usage: cur <slot> <ch>\n");
        else {
            int slot = parse_int(tokens[1]);
            int ch = parse_int(tokens[2]);
            uint16_t val;
            if (cta_ctdb_getPowerCurrent(slot, ch, &val) == CTA_L2CB_NO_ERROR) {
                printf("Slot %d Ch %d Current: %u (%.2f mA)\n", slot, ch, val, val * 0.485);
            } else {
                printf("Slot %d Ch %d Current: XXXX\n", slot, ch);
            }
        }
    } else if (strcmp(cmd, "under") == 0) {
        if (n < 2) printf("Usage: under <slot>\n");
        else {
            uint16_t val;
            int slot = parse_int(tokens[1]);
            if (cta_ctdb_getUnderCurrentErrors(slot, &val) == CTA_L2CB_NO_ERROR) {
                printf("Slot %d Under-current Errors: 0x%04X\n", slot, val);
            } else {
                printf("Slot %d Under-current Errors: 0xXXXX\n", slot);
            }
        }
    } else if (strcmp(cmd, "over") == 0) {
        if (n < 2) printf("Usage: over <slot>\n");
        else {
            uint16_t val;
            int slot = parse_int(tokens[1]);
            if (cta_ctdb_getOverCurrentErrors(slot, &val) == CTA_L2CB_NO_ERROR) {
                printf("Slot %d Over-current Errors: 0x%04X\n", slot, val);
            } else {
                printf("Slot %d Over-current Errors: 0xXXXX\n", slot);
            }
        }
    } else if (strcmp(cmd, "ctdb_fw") == 0) {
        if (n < 2) printf("Usage: ctdb_fw <slot>\n");
        else {
            uint16_t val;
            int slot = parse_int(tokens[1]);
            if (cta_ctdb_getFirmwareRevision(slot, &val) == CTA_L2CB_NO_ERROR) {
                printf("Slot %d CTDB Firmware Revision: 0x%04X\n", slot, val);
            } else {
                printf("Slot %d CTDB Firmware Revision: 0xXXXX\n", slot);
            }
        }
    } else if (strcmp(cmd, "debug") == 0) {
        g_in_debug_menu = 1;
        printf("Entered debug sub-menu. Type 'help' for commands or 'exit' to return.\n");
    } else if (strcmp(cmd, "sreg") == 0) {
        if (n < 3) {
            printf("Usage: sreg <slot> <addr> [val]\n");
        } else {
            int slot = parse_int(tokens[1]);
            int addr = parse_int(tokens[2]);
            if (n > 3) cta_ctdb_setSlaveRegister(slot, addr, parse_int(tokens[3]));
            else {
                uint16_t val;
                if (cta_ctdb_getSlaveRegister(slot, addr, &val) == CTA_L2CB_NO_ERROR) {
                    printf("Slot %d Reg 0x%02X: 0x%04X\n", slot, addr, val);
                } else {
                    printf("Slot %d Reg 0x%02X: 0xXXXX\n", slot, addr);
                }
            }
        }
    } else if (strcmp(cmd, "sregscan") == 0) {
        if (n < 2) {
            printf("Usage: sregscan <slot>\n");
        }else if (n > 2 && strcmp(tokens[2], "all") == 0) {
            int slot = parse_int(tokens[1]);
            for (int addr = 0x00; addr <= 0xFF; addr++) {
                uint16_t val;
                if (cta_ctdb_getSlaveRegister(slot, addr, &val) == CTA_L2CB_NO_ERROR) {
                    printf("0x%02X: 0x%04X  ", addr, val);
                } else {
                    printf("0x%02X: 0xXXXX  ", addr);
                }
                if ((addr + 1) % 8 == 0) printf("\n");
            }
        } else {
            int slot = parse_int(tokens[1]);
            for(unsigned i = 0; i < sizeof(ctdb_regs)/sizeof(ctdb_regs[0]); i++) {
                uint16_t val;
                if (cta_ctdb_getSlaveRegister(slot, ctdb_regs[i].addr, &val) == CTA_L2CB_NO_ERROR) {
                    printf("0x%02X %-10s : 0x%04X\n", ctdb_regs[i].addr, ctdb_regs[i].name, val);
                } else {
                    printf("0x%02X %-10s : 0xXXXX\n", ctdb_regs[i].addr, ctdb_regs[i].name);
                }
            }
        }
        printf("\n");
    } else if (strcmp(cmd, "allsregscan") == 0) {
        int slots[] = CTA_L2CB_SLOT_LIST;
        if (n > 1 && strcmp(tokens[1], "all") == 0) {
            printf("     ");
            for (int slot = 0; slot < CTA_L2CB_SLOT_COUNT; slot++) {
                printf("  Slot%02d", slots[slot]);
            }
            printf("\n");
            for (int addr = 0x00; addr <= 0xFF; addr++) {
                printf("0x%02X:", addr);
                for (int slot = 0; slot < CTA_L2CB_SLOT_COUNT; slot++) {
                    uint16_t val;
                    if (cta_ctdb_getSlaveRegister(slots[slot], addr, &val) == CTA_L2CB_NO_ERROR) {
                        printf("  0x%04X", val);
                    } else {
                        printf("  0xXXXX");
                    }
                }
                printf("\n");
            }
        } else {
            printf("                ");
            for (int slot = 0; slot < CTA_L2CB_SLOT_COUNT; slot++) {
                printf("  Slot%02d", slots[slot]);
            }
            printf("\n");
            for(unsigned i = 0; i < sizeof(ctdb_regs)/sizeof(ctdb_regs[0]); i++) {
                printf("0x%02X %-10s:", ctdb_regs[i].addr, ctdb_regs[i].name);
                for (int slot = 0; slot < CTA_L2CB_SLOT_COUNT; slot++) {
                    uint16_t val;
                    if (cta_ctdb_getSlaveRegister(slots[slot], ctdb_regs[i].addr, &val) == CTA_L2CB_NO_ERROR) {
                        printf("  0x%04X", val);
                    } else {
                        printf("  0xXXXX");
                    }
                }
                printf("\n");
            }
        }
        printf("\n");
    } else if (strcmp(cmd, "reg") == 0) {
        if (n < 2) {
            printf("Usage: reg <addr> [val]\n");
        } else {
            int addr = parse_int(tokens[1]);
            if (n > 2) IOWR_16DIRECT(BASE_CTA_L2CB, addr, parse_int(tokens[2]));
            else {
                uint16_t val = IORD_16DIRECT(BASE_CTA_L2CB, addr);
                printf("L2CB Reg 0x%02X: 0x%04X\n", addr, val);
            }
        }
    } else if (strcmp(cmd, "regscan") == 0) {
        if (n > 1 && strcmp(tokens[1], "all") == 0) {
            for (int addr = 0x00; addr <= 0xFE; addr += 2) {
                uint16_t val = IORD_16DIRECT(BASE_CTA_L2CB, addr);
                printf("0x%02X: 0x%04X  ", addr, val);
                if (((addr / 2) + 1) % 8 == 0) printf("\n");
            }
        } else {
            for(unsigned i = 0; i < sizeof(l2cb_regs)/sizeof(l2cb_regs[0]); i++) {
                uint16_t val = IORD_16DIRECT(BASE_CTA_L2CB, l2cb_regs[i].addr);
                printf("0x%02X %-12s : 0x%04X\n", l2cb_regs[i].addr, l2cb_regs[i].name, val);
            }
        }
        printf("\n");
    } else if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
        print_help();
    } else if (strcmp(cmd, "exit") == 0 || strcmp(cmd, "quit") == 0) {
        exit(0);
    } else {
        printf("Unknown command: %s. Type 'help' for available commands.\n", cmd);
    }
}

// ============================================================================
// Main
// ============================================================================

int main(int argc, char** argv) {
    const char* dev = smc_default_device();
    FILE* input = stdin;
    int interactive = isatty(fileno(stdin));

    if (argc > 1) {
        // If argument is a file, open it. Otherwise assume it's a device.
        if (access(argv[1], R_OK) == 0) {
            input = fopen(argv[1], "r");
            if (!input) {
                perror("Error opening file");
                return 1;
            }
            interactive = 0;
        } else {
            dev = argv[1];
            if (argc > 2) {
                input = fopen(argv[2], "r");
                if (!input) {
                    perror("Error opening file");
                    return 1;
                }
                interactive = 0;
            }
        }
    }

    if (interactive) {
        printf("L2 Trigger Direct CLI Client (C version)\n");
        printf("Opening SMC device: %s\n", dev);
    }

    if (smc_open(dev) != ERROR_NONE) {
        fprintf(stderr, "Failed to open SMC device: %s\n", dev);
        return 1;
    }

    char line[256];
    if (interactive) {
        printf("Type 'help' for available commands or 'exit' to quit.\n");
    }

    while (1) {
        if (interactive) {
            printf("%s> ", g_in_debug_menu ? "debug" : "l2trig_direct");
            fflush(stdout);
        }

        if (!fgets(line, sizeof(line), input)) break;
        process_line(line);
    }

    if (input != stdin) fclose(input);
    smc_close();
    return 0;
}
