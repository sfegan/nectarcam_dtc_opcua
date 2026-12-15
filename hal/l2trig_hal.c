#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "l2trig_hal.h"

ctdb_spi_readwrite_timing_t g_ctdb_spi_timing = {
    .addressing_wait_iters = 16,  // about 0.2us
    .readwrite_wait_iters = 16,  // about 0.2us
    .timeout_iters = 10  // 20us (more than enough to cover 8.4 us SPI read/write cycle)
};

l1_readwrite_timing_t g_l1_timing = {
    .addressing_wait_iters = 16,  // about 0.2us
    .busy_timeout_us = 10000  // 10ms: DELAY_BUSY clears only after several L1 signals on the channel
};

ts_trigger_timing_t g_timestamp_timing = {
    .edge_delay_iters = 16,  // about 0.2us
    .latch_delay_iters = 64, // about 0.8us
    .unchanged_iters = 16
};

static uint64_t monotonic_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)(ts.tv_nsec / 1000);
}

// Wait for STAT bit 1 (DELAY_BUSY) to clear for the channel selected in L1SEL.
// Per the L2CB manual (v17, L1MSK/L1DEL description), the bit must be checked
// before changing a channel's delay; other channels can be set immediately,
// and readiness requires the occurrence of several L1 signals on the channel.
int cta_l2cb_l1_wait(void)
{
    uint64_t t0 = monotonic_us();
    while (testBitVal16(IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_STAT), BIT_CTA_L2CB_STAT_DELAY_BUSY))
    {
        if (monotonic_us() - t0 >= g_l1_timing.busy_timeout_us) return CTA_L2CB_ERROR_TIMEOUT;
    }
    return CTA_L2CB_NO_ERROR;
}

// set trigger delay for a CTDB trigger cluster/channel
// delay codes above CTA_L2CB_L1DEL_MAX are clipped to CTA_L2CB_L1DEL_MAX
// if a previous delay change on this channel is still in progress (DELAY_BUSY),
// waits for it to complete; on timeout the delay is not written
// returns CTA_L2CB_NO_ERROR on success,
// returns CTA_L2CB_ERROR_TIMEOUT on timeout error
int cta_l2cb_setL1TriggerDelay(uint16_t _slot, uint16_t _channel, uint16_t _delay)
{
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	if(_channel < CTA_L2CB_CHANNEL_MIN || _channel > CTA_L2CB_CHANNEL_MAX) return CTA_L2CB_INVALID_PARAMETER;

	cta_l2cb_l1sel(_slot, _channel);
    cta_l2cb_delay_cycles(g_l1_timing.addressing_wait_iters);

	// wait for any previous delay change on the selected channel to complete
	// (was SPIBUSY, which relates to CTDB SPI transfers, not delays; SJF 2026-12-15)
	int err = cta_l2cb_l1_wait();
	if (err != CTA_L2CB_NO_ERROR) return err;

	if (_delay > CTA_L2CB_L1DEL_MAX) _delay = CTA_L2CB_L1DEL_MAX; // Limit to maximum delay code SJF 2026-12-14
	IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_L1DEL, _delay);
	return CTA_L2CB_NO_ERROR;
}

// get trigger delay for a CTDB trigger cluster/channel
// returns the delay value last written for the channel (reading does not need
// to wait for DELAY_BUSY)
// returns CTA_L2CB_NO_ERROR on success
int cta_l2cb_getL1TriggerDelay_err(uint16_t _slot, uint16_t _channel, uint16_t* _delay)
{
	if (!_delay) return CTA_L2CB_INVALID_PARAMETER;
	if (!cta_l2cb_isValidSLot(_slot)) return CTA_L2CB_INVALID_PARAMETER;
	if(_channel < CTA_L2CB_CHANNEL_MIN || _channel > CTA_L2CB_CHANNEL_MAX) return CTA_L2CB_INVALID_PARAMETER;

	cta_l2cb_l1sel(_slot, _channel);
    cta_l2cb_delay_cycles(g_l1_timing.addressing_wait_iters);

	*_delay = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_L1DEL);
	return CTA_L2CB_NO_ERROR;
}

int cta_l2cb_spi_read(uint16_t _slot, uint16_t _register, uint16_t* _value)
{
    // Ansatz: no previous SPI read/write is in progress when this function is called.
    // cta_l2cb_spi_read and cta_l2cb_spi_write wait for completion before returning

    if (!_value) return CTA_L2CB_INVALID_PARAMETER;
    if (!cta_l2cb_isValidSLot((int)_slot)) return CTA_L2CB_INVALID_PARAMETER;

    uint16_t config = (_register & 0xff) | ((_slot & 0x1f) << 8);
    IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_SPAD, config);

    cta_l2cb_delay_cycles(g_ctdb_spi_timing.addressing_wait_iters);

    uint32_t timeout_count = g_ctdb_spi_timing.timeout_iters;
    while (testBitVal16(IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_STAT), BIT_CTA_L2CB_STAT_SPIBUSY))
    {
        if (--timeout_count == 0) return CTA_L2CB_ERROR_TIMEOUT;
    }

    cta_l2cb_delay_cycles(g_ctdb_spi_timing.readwrite_wait_iters);

    *_value = IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_SPRX);
    return CTA_L2CB_NO_ERROR;
}

int cta_l2cb_spi_write(uint16_t _slot, uint16_t _register, uint16_t _value)
{
    // Ansatz: no previous SPI read/write is in progress when this function is called.
    // cta_l2cb_spi_read and cta_l2cb_spi_write wait for completion before returning

    if (!cta_l2cb_isValidSLot((int)_slot)) return CTA_L2CB_INVALID_PARAMETER;

    IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_SPTX, _value);

    cta_l2cb_delay_cycles(g_ctdb_spi_timing.readwrite_wait_iters);

    uint16_t config = (_register & 0xff) | ((_slot & 0x1f) << 8) | 0x8000;
    IOWR_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_SPAD, config);

    cta_l2cb_delay_cycles(g_ctdb_spi_timing.addressing_wait_iters);

    uint32_t timeout_count = g_ctdb_spi_timing.timeout_iters;
    while (testBitVal16(IORD_16DIRECT(BASE_CTA_L2CB, ADDR_CTA_L2CB_STAT), BIT_CTA_L2CB_STAT_SPIBUSY))
    {
        if (--timeout_count == 0) return CTA_L2CB_ERROR_TIMEOUT;
    }

    return CTA_L2CB_NO_ERROR;
}
