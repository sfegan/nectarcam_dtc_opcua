/*
 * l2trig_hal.h
 *
 *  Created on: Dec 1, 2017
 *      Author: marekp
 *
 * Register Access Level Hardware Interface for the L2 trigger Controller Board (L2CB)
 * and its CTDB Boards inside the trigger crate.
 *
 * Hardware hierarchy:
 *
 * L2 Trigger Crate
 *  |
 *  |-- L2CB
 *       |
 *       |-- CTDB at slot 1..9 and 13..21
 *            |
 *            |-- Trigger Channel
 *            |
 *            |-- Power Channel
 *
 */

#ifndef SOURCE_DIRECTORY__SRC_CTAPOWER_L2CB_HAL_H_
#define SOURCE_DIRECTORY__SRC_CTAPOWER_L2CB_HAL_H_

#include <time.h>
#include <stdint.h>
#include "unistd.h"
#include "smc.h"
#include "bits.h"

#undef CEXTERN
#ifdef __cplusplus
    #define CEXTERN extern "C"
#else
    #define CEXTERN extern
#endif

typedef struct {
    uint32_t addressing_wait_iters;
    uint32_t readwrite_wait_iters;
    uint32_t timeout_iters;
} ctdb_spi_readwrite_timing_t;

CEXTERN ctdb_spi_readwrite_timing_t g_ctdb_spi_timing;

typedef struct {
	uint32_t addressing_wait_iters;
    uint32_t busy_timeout_us;	// max wait for DELAY_BUSY to clear before setting a delay
} l1_readwrite_timing_t;

CEXTERN l1_readwrite_timing_t g_l1_timing;

typedef struct {
	uint32_t edge_delay_iters;
	uint32_t latch_delay_iters;
	uint32_t unchanged_iters;
} ts_trigger_timing_t;

CEXTERN ts_trigger_timing_t g_timestamp_timing;

static inline void cta_l2cb_delay_cycles(volatile uint32_t cycles)
{
    smc_busy_wait((unsigned int)cycles);
}

#define BASE_CTA_L2CB			0x00

#define ADDR_CTA_L2CB_CTRL		0x00
#define BIT_CTA_L2CB_CTRL_TIB_TRIG_BUSY_BLOCK	 0
#define BIT_CTA_L2CB_CTRL_CLOCK_SOURCE_LOCAL	 1	// 1 = fake TIB_CLK/TIB_PPS from local oscillator QOSC2 (test), 0 = TIB (fw 032+)
#define BIT_CTA_L2CB_CTRL_L1A_BACKLOOP			 2	// 1 = L1A generated internally from trigger-up (test), 0 = TIB_EVENT_T (fw 032+)
#define BIT_CTA_L2CB_CTRL_L1A_BUSY_SEQUENCE		 3	// 1 = forward L1A only after previous L1A/FEB-BUSY cycle completed (fw 032+)
#define BIT_CTA_L2CB_CTRL_BUSY_GLITCH_FILTER_EN	 12
#define BIT_CTA_L2CB_CTRL_MCF_EN		         13
#define BIT_CTA_L2CB_CTRL_CT_CLEAR               14
#define BIT_CTA_L2CB_CTRL_LATCH_TIMESTAMP		 15

#define ADDR_CTA_L2CB_STAT		0x02
#define BIT_CTA_L2CB_STAT_SPIBUSY		0
#define BIT_CTA_L2CB_STAT_DELAY_BUSY	1
#define BIT_CTA_L2CB_STAT_TIB_BUSY_STUCK	2	// 1 = TIB is in (stuck) busy state
#define BIT_CTA_L2CB_STAT_TIB_SPARE0		3	// connected to TIB_SPARE_0
#define BIT_CTA_L2CB_STAT_CLK_PPS_ALIGNED	4	// 1 = CTDB_CLK pattern aligned to the PPS (after PLL lock) (fw 032+)
#define BIT_CTA_L2CB_STAT_PPS_PHASE_ERROR	5	// 1 = PPS arrived at unexpected CTDB_CLK phase (sticky until next PLL lock)
#define BIT_CTA_L2CB_STAT_CLK_OUTPUTS_RUNNING	6	// 1 = CTDB_CLK/CTDB_PPS outputs running, 0 = muted
#define BIT_CTA_L2CB_STAT_TIB_CLK_LOCKED	7	// 1 = TIB clock DCM and PLL locked
#define BIT_CTA_L2CB_STAT_CLOCK_SOURCE_LOCAL	8	// active clock source: 0 = TIB, 1 = QOSC2 (follows CTRL bit 1 after switch-over)
#define BIT_CTA_L2CB_STAT_CLK_LOCK_LOST		9	// 1 = no stable DCM/PLL lock for more than 200 ms (e.g. no TIB clock)
#define BIT_CTA_L2CB_STAT_BUSY_TIMEOUT		10	// 1 = FEB-BUSY did not follow an L1A within BUSY_TIMEOUT (sticky, RWC: write 1 to clear)

#define ADDR_CTA_L2CB_SPAD		0x04		// SPI Address register
#define ADDR_CTA_L2CB_SPTX		0x06		// SPI TX Data Register
#define ADDR_CTA_L2CB_SPRX		0x08		// SPI RX Data Register
#define ADDR_CTA_L2CB_TSTMP0	0x0a		// latched timestamp, bits 15..0
#define ADDR_CTA_L2CB_TSTMP1	0x0c		// latched timestamp, bits 31..16
#define ADDR_CTA_L2CB_TSTMP2	0x0e		// latched timestamp, bits 47..32
#define ADDR_CTA_L2CB_TEST		0x10		// Test Register, 16 bit r/w
#define ADDR_CTA_L2CB_L1SEL		0x12		// L1 Trigger channel select for masking and up delay adjust
#define ADDR_CTA_L2CB_L1MSK		0x14		// L1 Trigger mask for channels of selected L2-crate slot
#define ADDR_CTA_L2CB_L1DEL		0x16		// L1 Trigger Delay in 32.64 ps steps, codes 0..151 (0..4.93 ns)
#define CTA_L2CB_L1DEL_MAX		0x0097		// Maximum L1 trigger delay code (151)
#define CTA_L2CB_L1DEL_STEP_PS	32.64		// L1 trigger delay step in ps (151 x 32.64 ps = 4.93 ns)
#define ADDR_CTA_L2CB_MUTHR		0x18		// Muon threshold, amount of L1s, causing a Muon-trigger,
#define ADDR_CTA_L2CB_MUDEL		0x20		// Muon trigger window, in multiples of 20ns (3-bit, v14+)
#define CTA_L2CB_MUDEL_MAX		0x0007		// Maximum MCF delay code (7 x 20 ns = 140 ns)
#define CTA_L2CB_MUDEL_STEP_NS	20.0		// MCF delay step in ns
#define ADDR_CTA_L2CB_L1DT		0x22		// L1 dead time in multiples of 5ns
#define ADDR_CTA_L2CB_TIBEVCT   0x24        // TIB event count (removed in v027+)
#define ADDR_CTA_L2CB_BSYMSKL   0x26        // BUSY enable for CTDB slots 1 to 9 (L2-crate, left side), bit0=slot1
#define ADDR_CTA_L2CB_BSYMSKR   0x28		// BUSY enable for CTDB slots 13 to 21 (L2-crate, right side), bit0=slot13
#define ADDR_CTA_L2CB_BSYSTATL  0x2A        // CTDB-BUSY stuck at slots 1 to 9 (L2-crate, left side), bit0=slot1
#define ADDR_CTA_L2CB_BSYSTATR  0x2C        // CTDB-BUSY stuck at slots 13 to 21 (L2-crate, right side), bit0=slot13
#define ADDR_CTA_L2CB_TIBCAMTCTL  0x2E      // TIB trigger input counter, bits 15..0 (v027+)
#define ADDR_CTA_L2CB_TIBCAMTCTH  0x30      // TIB trigger input counter, bits 31..16 (v027+)
#define ADDR_CTA_L2CB_TIBEVENTCTL 0x32      // TIB trigger output counter (L1A), bits 15..0 (v027+)
#define ADDR_CTA_L2CB_TIBEVENTCTH 0x34      // TIB trigger output counter (L1A), bits 31..16 (v027+)
#define ADDR_CTA_L2CB_BUSY_TIMEOUT 0x36     // Max time between L1A and FEB-BUSY in 1 us steps, 8 bit (fw 032+)
#define CTA_L2CB_BUSY_TIMEOUT_MAX 0x00FF    // Maximum BUSY timeout code (255 us)

#define ADDR_CTA_L2CB_FREV		0xfe		// Firmware Revision

// *** CTDB spi bus register ***
#define ADDR_CTA_CTDB_PONF		0x00		// power on/off registers
#define BASE_CTA_CTDB_CUR  		0x01		// base address of the 15 adc values readback registers (0x1 - 0xf)
#define ADDR_CTA_CTDB_CUR_00	0x10		// Current of the CTDB itself
#define ADDR_CTA_CTDB_CUR_MIN	0x11		// global FEB current lower limit
#define ADDR_CTA_CTDB_CUR_MAX	0x12		// global FEB current upper limit
#define ADDR_CTA_CTDB_OVER_CUR	0x13		// over current detected status register
#define ADDR_CTA_CTDB_UNDER_CUR	0x14		// under current detected status register
#define ADDR_CTA_CTDB_CTRL		0x20		// control register
#define ADDR_CTA_CTDB_STAT		0x21		// status register
#define ADDR_CTA_CTDB_L1A_CTL   0x22        // L1A trigger counter lsw (bits 0..15)
#define ADDR_CTA_CTDB_L1A_CTH   0x23        // L1A trigger counter msw (bits 16..31)
#define BASE_CTA_CTDB_L1_CTL_00 0x30        // Base for L1 trigger counter lsw (bits 0..15)
#define BASE_CTA_CTDB_L1_CTH_00 0x31        // Base for L1 trigger counter msw (bits 16..31)
#define ADDR_CTA_CTDB_CTRL_BC	0xA0		// control register broadcast
#define ADDR_CTA_CTDB_PON_TIME  0xFB		// power on time in seconds, read-only, reset on power cycle
#define ADDR_CTA_CTDB_POFF_TIME 0xFC		// power off time in seconds, read-only, reset on power cycle
#define ADDR_CTA_CTDB_ADC_SRATE	0xFD		// adc rate register
#define ADDR_CTA_CTDB_DEBUG		0xFE		// programmable usage of the test pins sel0..3
#define ADDR_CTA_CTDB_FREV		0xff		// firmware revision

#define BIT_CTA_CTDB_STAT_ERROR    0		// over or under current error bit
#define BIT_CTA_CTDB_STAT_ADC_OK   1		// adc values available

// *** HAL error codes definitions
#define CTA_L2CB_NO_ERROR 			0
#define CTA_L2CB_ERROR_TIMEOUT		1
#define CTA_L2CB_INVALID_PARAMETER 	2

inline static const char* cta_l2cb_getErrorString(int _error)
{
	switch (_error) {
	case CTA_L2CB_NO_ERROR: return "NO ERROR";
	case CTA_L2CB_ERROR_TIMEOUT: return "TIMEOUT ERROR";
	case CTA_L2CB_INVALID_PARAMETER: return "INVALID PARAMETER";
	default:
		return "UKNOWN ERROR";
	}
}

#define CTA_L2CB_CHANNEL_MIN		1
#define CTA_L2CB_CHANNEL_MAX		15
#define CTA_L2CB_CHANNEL_COUNT		15

#define CTA_L2CB_SLOT_LIST			{ 1, 2, 3, 4, 5, 6, 7, 8, 9, 13,14,15,16,17,18,19,20,21}
#define CTA_L2CB_SLOT_COUNT			18

// checks, if a slot is a valid slot
// return 1 if the slot is a valid existing slot
// return 0 if te slot does not exists
inline static int cta_l2cb_isValidSLot(int _slot)
{
	if (_slot>=1 && _slot<=9) return 1;
	if (_slot>=13 && _slot<=21) return 1;
	return 0;
}

inline static uint32_t cta_l2cb_validSlotMask()
{
	return (1U<<1) | (1U<<2) | (1U<<3) | (1U<<4) | (1U<<5) | (1U<<6) | (1U<<7) | (1U<<8) | (1U<<9)
		| (1U<<13) | (1U<<14) | (1U<<15) | (1U<<16) | (1U<<17) | (1U<<18) | (1U<<19) | (1U<<20) | (1U<<21);
}

// reads timestamp value
// for internal use only
// returns 48-bit timestamp in ticks (8ns per tick)
static inline uint64_t cta_l2cb_readTimestamp(void)
{
	uint64_t ts_start=0;

	// Read current values. Fences are now inside IORD_16DIRECT.
	uint16_t ts0 = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_TSTMP0);
	uint16_t ts1 = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_TSTMP1);
	uint16_t ts2 = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_TSTMP2);

	ts_start = ts0;
	ts_start |= (uint64_t)ts1 << 16;
	ts_start |= (uint64_t)ts2 << 32;

	uint64_t ts=0;
	unsigned iter = 0;
	do {
		// Latch timestamp with a 0->1 transition of the latch bit.
		uint16_t ctrl = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL);
		
		// 1. Ensure bit is 0
		ctrl = changeBitVal16(ctrl, BIT_CTA_L2CB_CTRL_LATCH_TIMESTAMP, 0);
		IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL, ctrl);
		
		// Small delay to ensure the '0' is registered by the FPGA logic
		cta_l2cb_delay_cycles(g_timestamp_timing.edge_delay_iters);
		
		// 2. 0->1 transition
		ctrl = changeBitVal16(ctrl, BIT_CTA_L2CB_CTRL_LATCH_TIMESTAMP, 1);
		IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL, ctrl);

		// 3. Wait for FPGA to capture and stabilize the 48-bit value in readout registers.
		cta_l2cb_delay_cycles(g_timestamp_timing.latch_delay_iters);

		// Read latched values. Fences are now inside IORD_16DIRECT.
		uint16_t ts0 = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_TSTMP0);
		uint16_t ts1 = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_TSTMP1);
		uint16_t ts2 = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_TSTMP2);

		ts = ts0;
		ts |= (uint64_t)ts1 << 16;
		ts |= (uint64_t)ts2 << 32;
	} while (ts == ts_start && ++iter < g_timestamp_timing.unchanged_iters); 
	
	return ts;
}

// reads timestamp value in nanoseconds
static inline int cta_l2cb_readTimestampNS(int64_t* _timestamp_ns)
{
	if (!_timestamp_ns) return CTA_L2CB_INVALID_PARAMETER;
	*_timestamp_ns = (int64_t)(cta_l2cb_readTimestamp() * 8);
	return CTA_L2CB_NO_ERROR;
}

// get the firmware revision 16bit value
static inline uint16_t cta_l2cb_getFirmwareRevision(void)
{
	return IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_FREV);
}

// get the configuration from the control register
static inline void cta_l2cb_getControlState(uint16_t* mcf_enabled, uint16_t* busy_glitch_filter_enabled, uint16_t* tib_trigger_busy_block_enabled)
{
	uint16_t value = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL);
	if(mcf_enabled) *mcf_enabled = testBitVal16(value, BIT_CTA_L2CB_CTRL_MCF_EN);
	if(busy_glitch_filter_enabled) *busy_glitch_filter_enabled = testBitVal16(value, BIT_CTA_L2CB_CTRL_BUSY_GLITCH_FILTER_EN);
	if(tib_trigger_busy_block_enabled) *tib_trigger_busy_block_enabled = testBitVal16(value, BIT_CTA_L2CB_CTRL_TIB_TRIG_BUSY_BLOCK);
}

static inline void cta_l2cb_setMCFEnabled(uint16_t _enabled)
{
	uint16_t val = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL);
	val = changeBitVal16(val, BIT_CTA_L2CB_CTRL_MCF_EN, _enabled);
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL, val);
}

static inline void cta_l2cb_setBusyGlitchFilterEnabled(uint16_t _enabled)
{
	uint16_t val = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL);
	val = changeBitVal16(val, BIT_CTA_L2CB_CTRL_BUSY_GLITCH_FILTER_EN, _enabled);
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL, val);
}

static inline void cta_l2cb_setTIBTriggerBusyBlockEnabled(uint16_t _enabled)
{
	uint16_t val = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL);
	val = changeBitVal16(val, BIT_CTA_L2CB_CTRL_TIB_TRIG_BUSY_BLOCK, _enabled);
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL, val);
}

// get the raw control register
static inline uint16_t cta_l2cb_getControlRegister(void)
{
	return IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL);
}

// get the raw status register
static inline uint16_t cta_l2cb_getStatusRegister(void)
{
	return IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_STAT);
}

// select the clock source: 1 = local oscillator QOSC2 (test mode), 0 = TIB.
// On a change the CTDB clock and PPS outputs are muted until the PLL has
// relocked and the next PPS has arrived (up to about 1.1 s). (fw 032+)
static inline void cta_l2cb_setClockSourceLocal(uint16_t _local)
{
	uint16_t val = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL);
	val = changeBitVal16(val, BIT_CTA_L2CB_CTRL_CLOCK_SOURCE_LOCAL, _local);
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL, val);
}

// L1A back-loop: 1 = L1A to the CTDBs generated internally from the up-going
// trigger (test mode), 0 = L1A from the TIB (TIB_EVENT_T). (fw 032+)
static inline void cta_l2cb_setL1ABackloopEnabled(uint16_t _enabled)
{
	uint16_t val = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL);
	val = changeBitVal16(val, BIT_CTA_L2CB_CTRL_L1A_BACKLOOP, _enabled);
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL, val);
}

// L1A/FEB-BUSY sequence: 1 = forward an L1A only if FEB-BUSY is off and the
// previous L1A's FEB-BUSY came on within BUSY_TIMEOUT and went off again;
// 0 = forward all L1As. (fw 032+)
static inline void cta_l2cb_setL1ABusySequenceEnabled(uint16_t _enabled)
{
	uint16_t val = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL);
	val = changeBitVal16(val, BIT_CTA_L2CB_CTRL_L1A_BUSY_SEQUENCE, _enabled);
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL, val);
}

// BUSY timeout in us (0-255): max time between an L1A and the FEB-BUSY (fw 032+)
static inline uint16_t cta_l2cb_getBusyTimeout(void)
{
	return IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_BUSY_TIMEOUT) & 0x00FF;
}

static inline void cta_l2cb_setBusyTimeout(uint16_t _timeout_us)
{
	if (_timeout_us > CTA_L2CB_BUSY_TIMEOUT_MAX) _timeout_us = CTA_L2CB_BUSY_TIMEOUT_MAX;
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_BUSY_TIMEOUT, _timeout_us);
}

// clear the sticky BUSY timeout flag (STAT bit 10, write 1 to clear) (fw 032+)
static inline void cta_l2cb_clearBusyTimeoutError(void)
{
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_STAT, (uint16_t)(1 << BIT_CTA_L2CB_STAT_BUSY_TIMEOUT));
}

// ***** Helper Functions to set and get muon candidate flag (MCF) parameters

static inline uint16_t cta_l2cb_getMCFThreshold()
{
	return IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_MUTHR) & 0x01FF;
}

static inline void cta_l2cb_setMCFThreshold(uint16_t _threshold)
{
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_MUTHR, _threshold & 0x01FF);
}

static inline uint16_t cta_l2cb_getMCFDelay()
{
	return IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_MUDEL) & 0x0007; // 3-bit register (manual v17) SJF 2026-12-15
}

// set MCF delay (muon trigger window); codes above CTA_L2CB_MUDEL_MAX are clipped
static inline void cta_l2cb_setMCFDelay(uint16_t _delay)
{
	if (_delay > CTA_L2CB_MUDEL_MAX) _delay = CTA_L2CB_MUDEL_MAX;
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_MUDEL, _delay);
}

// ***** Helper Functions to set and get L1 deadtime (L1DT) parameter

static inline uint16_t cta_l2cb_getL1Deadtime()
{
	return IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_L1DT) & 0x00FF;
}

static inline void cta_l2cb_setL1Deadtime(uint16_t _delay)
{
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_L1DT, _delay & 0x00FF);
}

// ***** Helper Functions to get and reset TIB counters (v027+)

static inline uint32_t cta_l2cb_getTIBCameraInputCount(void)
{
	// Read low 16 bits first to latch high 16 bits
	uint16_t in_l = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_TIBCAMTCTL);
	uint16_t in_h = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_TIBCAMTCTH);
	return (uint32_t)in_l | ((uint32_t)in_h << 16);
}

static inline uint32_t cta_l2cb_getTIBEventOutputCount(void)
{
	// Read low 16 bits first to latch high 16 bits
	uint16_t out_l = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_TIBEVENTCTL);
	uint16_t out_h = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_TIBEVENTCTH);
	return (uint32_t)out_l | ((uint32_t)out_h << 16);
}

static inline void cta_l2cb_resetTIBCounters(void)
{
	// Use bit 14 (CT_CLEAR) to reset both 32-bit counters (v027+)
	uint16_t val = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL);
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL, val | (1 << BIT_CTA_L2CB_CTRL_CT_CLEAR));
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_CTRL, val & ~(1 << BIT_CTA_L2CB_CTRL_CT_CLEAR));
}

// ***** Helper Functions to set and get BUSY enable for all slots (BSYMSKL and BSYMSKR)

static inline void cta_l2cb_setBusyEnableMask(uint32_t enable_mask)
{
	// Bits 1-9 and 13-21 correspond to slots 1-9 and 13-21. Bits 0,10,11,12 and 22-31 are unused
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_BSYMSKL, (enable_mask>>1)&0x01FF);
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_BSYMSKR, (enable_mask>>13)&0x01FF);
}

static inline uint32_t cta_l2cb_getBusyEnableMask()
{
	// Bits 1-9 and 13-21 correspond to slots 1-9 and 13-21. Bits 0,10,11,12 and 22-31 are unused
	uint32_t enable_mask;
	enable_mask  = (uint32_t)(IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_BSYMSKL) & 0x01FF) << 1;
	enable_mask |= (uint32_t)(IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_BSYMSKR) & 0x01FF) << 13;
	return enable_mask;
}

static inline void cta_l2cb_setBusyEnableSlot(uint16_t _slot, int _on)
{
	if (!cta_l2cb_isValidSLot(_slot)) return;
	uint32_t mask = cta_l2cb_getBusyEnableMask();
	if (_on) mask |= (1U << _slot);
	else mask &= ~(1U << _slot);
	cta_l2cb_setBusyEnableMask(mask);
}

// ***** Helper Functions to get BUSY stuck status for all slots (BSYSTATL and BSYSTATR)

static inline uint32_t cta_l2cb_getBusyStuck()
{
	// Bits 1-9 and 13-21 correspond to slots 1-9 and 13-21. Bits 0,10,11,12 and 22-31 are unused
	uint32_t stuck_mask;
	stuck_mask  = (uint32_t)(IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_BSYSTATL) & 0x01FF) << 1;
	stuck_mask |= (uint32_t)(IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_BSYSTATR) & 0x01FF) << 13;
	return stuck_mask;
}

// ***** Helper Functions to set trigger enabled status and delays

// select CTDB trigger cluster/channels by selecting a CTDB slot and CTDB cluster/channel
// for internal use only
static inline void cta_l2cb_l1sel(uint16_t _slot, uint16_t _channel)
{
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_L1SEL, ((_slot & 0x1f) << 4) | (_channel & 0xf));
}

// set trigger enabled status for CTDB trigger cluster/channels
static inline void cta_l2cb_setL1TriggerEnabled(uint16_t _slot, uint16_t _enabled)
{
	cta_l2cb_l1sel(_slot, 0); // channel parameter does matter at this point
    cta_l2cb_delay_cycles(g_l1_timing.addressing_wait_iters);
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_L1MSK, _enabled & 0xFFFE);
}

// get trigger enabled status for CTDB trigger cluster/channels
static inline uint16_t cta_l2cb_getL1TriggerEnabled(uint16_t _slot)
{
	cta_l2cb_l1sel(_slot, 0); // channel parameter does matter at this point
    cta_l2cb_delay_cycles(g_l1_timing.addressing_wait_iters);
	return IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_L1MSK);
}

// set trigger enabled status for given CTDB trigger cluster/channel
static inline int cta_l2cb_setL1TriggerChannelEnabled(uint16_t _slot, uint16_t _channel, uint16_t _on)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	if(_channel < CTA_L2CB_CHANNEL_MIN || _channel > CTA_L2CB_CHANNEL_MAX) return CTA_L2CB_INVALID_PARAMETER;
	cta_l2cb_l1sel(_slot, 0); // channel parameter does matter at this point
    cta_l2cb_delay_cycles(g_l1_timing.addressing_wait_iters);
	uint16_t val=IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_L1MSK);
	val=changeBitVal16(val,_channel, _on);
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_L1MSK, val);
	return CTA_L2CB_NO_ERROR;
}

// get trigger enabled status for CTDB trigger cluster/channel
static inline uint16_t cta_l2cb_getL1TriggerChannelEnabled(uint16_t _slot, uint16_t _channel)
{
	if (!cta_l2cb_isValidSLot(_slot)) return 0xFFFF;
	if(_channel < CTA_L2CB_CHANNEL_MIN || _channel > CTA_L2CB_CHANNEL_MAX) return 0xFFFF;
	cta_l2cb_l1sel(_slot, 0); // channel parameter does matter at this point
    cta_l2cb_delay_cycles(g_l1_timing.addressing_wait_iters);
	return testBitVal16(IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_L1MSK), _channel);
}

// wait for STAT bit 1 (DELAY_BUSY) to clear for the channel selected in L1SEL,
// for up to g_l1_timing.busy_timeout_us
// returns CTA_L2CB_NO_ERROR when clear, CTA_L2CB_ERROR_TIMEOUT on timeout
CEXTERN int cta_l2cb_l1_wait(void);

// set trigger delay for a CTDB trigger cluster/channel
// delay codes above CTA_L2CB_L1DEL_MAX are clipped to CTA_L2CB_L1DEL_MAX
// if a previous delay change on this channel is still in progress (DELAY_BUSY),
// it waits until complete or timeout; on timeout the delay is not written.
// Per the L2CB manual, DELAY_BUSY clears only after several L1 signals on the
// channel, and other channels can be set without waiting.
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
CEXTERN int cta_l2cb_setL1TriggerDelay(uint16_t _slot, uint16_t _channel, uint16_t _delay);

// get trigger delay for a CTDB trigger cluster/channel
// returns the delay value last written for the channel
// returns CTA_L2CB_NO_ERROR on success
CEXTERN int cta_l2cb_getL1TriggerDelay_err(uint16_t _slot, uint16_t _channel, uint16_t* _delay);

// get trigger delay for a CTDB trigger cluster/channel
// returns delay value that has been set last time
static inline uint16_t cta_l2cb_getL1TriggerDelay(uint16_t _slot, uint16_t _channel)
{
	uint16_t val = 0;
	cta_l2cb_getL1TriggerDelay_err(_slot, _channel, &val);
	return val;
}

// ***** Helper Functions for the SPI Interface to access registers of the CTDB modules

// reads a register from a CTDB at slot x
// valid register addresses are 0..255
// valid slot are 1..9 and 13..21
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
CEXTERN int cta_l2cb_spi_read(uint16_t _slot, uint16_t _register, uint16_t* _value);
// reads a register from a CTDB at slot x
// valid register addresses are 0..255
// valid slot are 1..9 and 13..21
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
CEXTERN int cta_l2cb_spi_write(uint16_t _slot, uint16_t _register, uint16_t _value);

// ***** Helper Functions to access registers aof the CTDB modules


// *** Helper Functions to control power of the CTDB channels


// set the CTDB Power On/Off Register
// bit 1..15 -> power channel 1..15
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_setPowerEnabled(uint16_t _slot, uint16_t _value)
{
	return cta_l2cb_spi_write(_slot, ADDR_CTA_CTDB_PONF, _value);
}

// set the CTDB Power On/Off Register
// bit 1..15 -> power channel 1..15
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline void cta_ctdb_setPowerEnabledToAll(uint16_t _on)
{
	int s;
	int value=(_on)?0xfffe:0x0;
	int slots[] = CTA_L2CB_SLOT_LIST;
	for(s=0;s<CTA_L2CB_SLOT_COUNT;s++) {
		cta_l2cb_spi_write((uint16_t)slots[s], ADDR_CTA_CTDB_PONF, (uint16_t)value);
	}
}

// get the CTDB Power On/Off Register
// bit 1..15 -> power channel 1..15
// returns readback value into *_value pointer
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_getPowerEnabled(uint16_t _slot, uint16_t* _value)
{
	return cta_l2cb_spi_read(_slot, ADDR_CTA_CTDB_PONF, _value);
}

// set the individual CTDB Power Channel On/Off
// _on : 1 = power requested to switch on , 0 = power requested to switch off
// returns CTA_L2CB_NO_ERROR on success
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_setPowerChannelEnabled(uint16_t _slot, uint16_t _channel, int _on)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	if(_channel < CTA_L2CB_CHANNEL_MIN || _channel > CTA_L2CB_CHANNEL_MAX) return CTA_L2CB_INVALID_PARAMETER;

	uint16_t val=0;
	int err;
	err=cta_ctdb_getPowerEnabled(_slot, &val);
	if (err!=CTA_L2CB_NO_ERROR) return err;
	val=changeBitVal16(val,_channel, _on);
	return cta_ctdb_setPowerEnabled(_slot, val);
}

// get the individual CTDB Power Channel On/Off status
// returns power on/off status into *_isOn pointer, 1 = power requested to be on , 0 = power requested to be off
// Note: it is possible, that a enabled power channel is not "on" because of an error condition (over/under current)
// returns CTA_L2CB_NO_ERROR on success
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_getPowerChannelEnabled(uint16_t _slot, uint16_t _channel, int* _isOn)
{
	if (!_isOn) return CTA_L2CB_INVALID_PARAMETER;
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	if(_channel < CTA_L2CB_CHANNEL_MIN || _channel > CTA_L2CB_CHANNEL_MAX) return CTA_L2CB_INVALID_PARAMETER;

	uint16_t val;
	int err;
	err=cta_ctdb_getPowerEnabled(_slot, &val);
	if (err!=CTA_L2CB_NO_ERROR) return err;
	*_isOn=testBitVal16(val,_channel);
	return CTA_L2CB_NO_ERROR;
}

// set the CTDB global max current limit
// bit 0..11 -> max value , 0.485mA / count
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_setPowerCurrentMax(uint16_t _slot, uint16_t _value)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	return cta_l2cb_spi_write(_slot, ADDR_CTA_CTDB_CUR_MAX, _value);
}

// get the CTDB global max current limit
// bit 0..11 -> max value , 0.485mA / count
// returns readback value via _value pointer
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_getPowerCurrentMax(uint16_t _slot, uint16_t* _value)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	return cta_l2cb_spi_read(_slot, ADDR_CTA_CTDB_CUR_MAX, _value);
}

// set the CTDB global min current limit
// bit 0..11 -> min value , 0.485mA / count
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_setPowerCurrentMin(uint16_t _slot, uint16_t _value)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	return cta_l2cb_spi_write(_slot, ADDR_CTA_CTDB_CUR_MIN, _value);
}

// get the CTDB global min current limit
// bit 0..11 -> min value , 0.485mA / count
// returns readback value via _value pointer
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_getPowerCurrentMin(uint16_t _slot, uint16_t* _value)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	return cta_l2cb_spi_read(_slot, ADDR_CTA_CTDB_CUR_MIN, _value);
}

// get the individual CTDB Power Channel current
// channel 0 returns CTDB own current
// channel 1..15 returns CTDB channel current...
// bit 0..11 -> adc value , 0.485mA / count
// returns adc value is read back into *_value pointer
// returns CTA_L2CB_NO_ERROR on success
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_getPowerCurrent(uint16_t _slot, uint16_t _channel, uint16_t* _value)
{
	uint16_t addr=0;
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	if (_channel>15) return CTA_L2CB_INVALID_PARAMETER;
	if (_channel>0) addr=BASE_CTA_CTDB_CUR+_channel-1; else addr=ADDR_CTA_CTDB_CUR_00;
	if (!_value) return CTA_L2CB_INVALID_PARAMETER;
	return cta_l2cb_spi_read(_slot, addr, _value);
}

// get the CTDB power channels under current error vector
// bits 1..15 bit -> channel status 1..15, bit set -> under current error occurred
// returns readback value via _value pointer
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_getUnderCurrentErrors(uint16_t _slot, uint16_t* _value)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	return cta_l2cb_spi_read(_slot, ADDR_CTA_CTDB_UNDER_CUR, _value);
}

// get the CTDB power channels over current error vector
// bits 1..15 bit -> channel status 1..15, bit set -> over current error occurred
// returns readback value via _value pointer
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_getOverCurrentErrors(uint16_t _slot, uint16_t* _value)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	return cta_l2cb_spi_read(_slot, ADDR_CTA_CTDB_OVER_CUR, _value);
}

// get the CTDB firmware revision
// bit 0..15 -> revision code
// returns readback value via _value pointer
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_getFirmwareRevision(uint16_t _slot, uint16_t* _value)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	return cta_l2cb_spi_read(_slot, ADDR_CTA_CTDB_FREV, _value);
}

// set the CTDB Debug Pins
// value bits 0..3 -> SEL0..3
// for internal use only
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_setDebugPins(uint16_t _slot, uint16_t _value)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	return cta_l2cb_spi_write(_slot, ADDR_CTA_CTDB_DEBUG, _value);
}

// get the CTDB Debug Pins
// value bits 0..3 -> SEL0..3
// for internal use only
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
static inline int cta_ctdb_getDebugPins(uint16_t _slot, uint16_t* _value)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	return cta_l2cb_spi_read(_slot, ADDR_CTA_CTDB_DEBUG, _value);
}

static inline int cta_ctdb_getSlaveRegister(uint16_t _slot, uint16_t _address, uint16_t* _value)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	return cta_l2cb_spi_read(_slot, _address, _value);
}

static inline int cta_ctdb_setSlaveRegister(uint16_t _slot, uint16_t _address, uint16_t _value)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	return cta_l2cb_spi_write(_slot, _address, _value);
}


// ***** Helper Functions to start, stop and read L1 scalers (v4+)

static inline void cta_ctdb_startAllL1Counters()
{
	cta_l2cb_spi_write(1, ADDR_CTA_CTDB_CTRL_BC, 0x0000); // broadcast disable counters
	cta_l2cb_spi_write(1, ADDR_CTA_CTDB_CTRL_BC, 0x4000); // broadcast reset counters
	cta_l2cb_spi_write(1, ADDR_CTA_CTDB_CTRL_BC, 0x0000); // broadcast clear reset bit
	cta_l2cb_spi_write(1, ADDR_CTA_CTDB_CTRL_BC, 0x2000); // broadcast enable counters
}

static inline void cta_ctdb_stopAllL1Counters()
{
	cta_l2cb_spi_write(1, ADDR_CTA_CTDB_CTRL_BC, 0x0000); // broadcast disable counters
}

static inline int cta_ctdb_readL1Counter(uint16_t _slot, uint16_t _channel, uint32_t* _value)
{
	uint16_t addr_l;
	uint16_t addr_h;
	uint16_t value16;
	int retval;

	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	if (_channel>15) return CTA_L2CB_INVALID_PARAMETER;
	if (!_value) return CTA_L2CB_INVALID_PARAMETER;

	if (_channel==0) {
		addr_l = ADDR_CTA_CTDB_L1A_CTL;
		addr_h = ADDR_CTA_CTDB_L1A_CTH;
	} else {
		addr_l = BASE_CTA_CTDB_L1_CTL_00 + (_channel<<1);
		addr_h = BASE_CTA_CTDB_L1_CTH_00 + (_channel<<1);
	}

	retval = cta_l2cb_spi_read(_slot, addr_l, &value16);
	if(retval == CTA_L2CB_NO_ERROR) {
		*_value = value16;
		retval = cta_l2cb_spi_read(_slot, addr_h, &value16);
		*_value |= ((uint32_t)value16)<<16;
	}

	return retval;
}


#endif /* SOURCE_DIRECTORY__SRC_CTAPOWER_L2CB_HAL_H_ */
