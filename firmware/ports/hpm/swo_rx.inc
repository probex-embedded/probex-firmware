/* SPDX-License-Identifier: BSD-3-Clause
 * The SWD session owns RX only. The ordinary CDC DMA engine remains the
 * sole producer, including across a wrap. No bytes are loaned to USB CDC. */
#include "swo.h"
#include "akalink_lite/profile.h"
extern bool probex_board_swo_rx(bool enable);
static swo_capture_t swo;
static cdc_uart_bridge_stats_t swo_baseline;

bool probex_swo_owned(void)
{
    return swo.state != 0U;
}

static void swo_release(void)
{
    if (!swo.state)
        return;
    swo_halt_rx_dma();
    probex_board_swo_rx(false);
    (void)uart_configure(&s_active_line_coding);
    /* No CDC loan can survive START. Restart with a clean ring even if
     * the last SWO transfer faulted or STOP left a full buffer. */
    (void)uart_rx_dma_start();
    swo.state = 0;
    cdc_uart_bridge_reset();
    probex_board_cdc_set_dtr(s_dtr);
}

void probex_swo_reset(void)
{
    if (swo.state)
        cdc_uart_bridge_reset();
}

static uint32_t swo_baud(void)
{
    uint32_t lcr = TARGET_UART->LCR;
    TARGET_UART->LCR = lcr | UART_LCR_DLAB_MASK;
    uint32_t div = (TARGET_UART->DLL & 255U) | ((TARGET_UART->DLM & 255U) << 8);
    TARGET_UART->LCR = lcr;
    uint32_t osc = UART_OSCR_OSC_GET(TARGET_UART->OSCR);
    return div ? clock_get_frequency(TARGET_UART_CLOCK) / (div * (osc ? osc : 32U)) : 0U;
}

/* DMA can complete after the interrupt was masked. Retire that span
 * here so a normal boundary does not abort the host recording. */
static bool swo_position(uint32_t *pos)
{
    /* With the consumer fixed, the free region can span at most two
     * contiguous transfers (before and after the ring boundary). */
    for (unsigned span = 0; span < 2U; ++span) {
        if (uart_rx_produced_bytes(pos))
            return true;
        cdc_uart_dma_isr();
    }
    return uart_rx_produced_bytes(pos);
}

/* Above the continuous range only the exact 10 Mbaud point is available. */
static bool swo_rate_supported(uint32_t baud)
{
    return (baud >= SWO_MIN_BAUD && baud <= SWO_CONTINUOUS_MAX) || baud == SWO_MAX_BAUD;
}

static probex_status_t swo_start(uint32_t baud)
{
    if (!swo_rate_supported(baud))
        return PROBER_STATUS_INVALID_ARGUMENT;
    if (swo.state || s_dtr || s_session_reset_requested || s_uart_tx_dma_active || s_uart_rx_loan_length ||
        s_uart_rx_dma_fault)
        return PROBER_STATUS_BUSY;
    struct cdc_line_coding cfg = {.dwDTERate = baud, .bDataBits = 8};
    if (uart_configure(&cfg) != status_success) {
        (void)uart_configure(&s_active_line_coding);
        return PROBER_STATUS_INVALID_ARGUMENT;
    }
    const uint32_t actual = swo_baud();
    const uint32_t error = actual > baud ? actual - baud : baud - actual;
    if (error > baud / 50U) {
        (void)uart_configure(&s_active_line_coding);
        return PROBER_STATUS_INVALID_ARGUMENT;
    }
    uint32_t pos;
    if (!swo_position(&pos) || s_uart_rx_dma_fault || !probex_board_swo_rx(true)) {
        (void)uart_configure(&s_active_line_coding);
        return PROBER_STATUS_BUSY;
    }
    uint32_t id = swo.id + 1U;
    swo = (swo_capture_t){.state = 1, .baud = actual, .first = pos, .id = id ? id : 1U};
    s_uart_rx_consumed_bytes = pos;
    s_uart_rx_discard_pending = false;
#ifdef PROBEX_HSLINK_CDC_SERVICE_IRQ
    s_cdc_service_port_ready = false;
#endif
    uart_collect_line_errors();
    swo_baseline = s_stats;
    uart_rx_dma_rearm();
    return PROBER_STATUS_OK;
}

probex_status_t probex_swo_command(uint8_t op, uint32_t arg, uint8_t *out, uint32_t cap, uint16_t *len)
{
    if (probex_board_info()->profile_id != AKALINK_LITE)
        return PROBER_STATUS_UNAVAILABLE;
    /* Static capability query, even while frozen. Do not service DMA or
     * inspect the capture. */
    if (op == SWO_RATES) {
        if (arg != 0U)
            return PROBER_STATUS_INVALID_ARGUMENT;
        const uint8_t count = SWO_MAX_BAUD > SWO_CONTINUOUS_MAX ? 1U : 0U;
        const uint16_t size = SWO_RATES_HEADER + 4U * count;
        if (cap < size)
            return PROBER_STATUS_OVERFLOW;
        out[0] = 1;
        out[1] = SWO_RATES;
        out[2] = SWO_ENCODING_NRZ;
        out[3] = count;
        probex_store_le32(out + 4, SWO_MIN_BAUD);
        probex_store_le32(out + 8, SWO_MAX_BAUD);
        probex_store_le32(out + 12, SWO_CONTINUOUS_MAX);
        if (count)
            probex_store_le32(out + SWO_RATES_HEADER, SWO_MAX_BAUD);
        *len = size;
        return PROBER_STATUS_OK;
    }
    if (cap < SWO_HEADER || ((op == SWO_START || op == SWO_READ) && cap == SWO_HEADER))
        return PROBER_STATUS_OVERFLOW;
    if (op > SWO_RELEASE)
        return PROBER_STATUS_INVALID_ARGUMENT;
    if (s_uart_dma_polled)
        cdc_uart_dma_isr();
    const uint32_t irq = uart_lock();
    probex_status_t status = PROBER_STATUS_OK;
    uint32_t n = 0, available = 0;
    uint32_t from = s_uart_rx_consumed_bytes;
    if (op == SWO_START) {
        status = swo_start(arg);
        if (status != PROBER_STATUS_OK)
            goto done;
        from = swo.first;
    } else if (op != SWO_CAPS) {
        if (!swo.state || swo.id != arg || s_session_reset_requested) {
            status = PROBER_STATUS_INVALID_STATE;
            goto done;
        }
        if (op == SWO_RELEASE) {
            swo_release();
        } else {
            if (swo.state == 1) {
                if (!swo_position(&swo.end)) {
                    status = PROBER_STATUS_BUSY;
                    goto done;
                }
                uart_collect_line_errors();
                if (s_stats.uart_rx_overrun_errors != swo_baseline.uart_rx_overrun_errors)
                    swo.flags |= SWO_GAP;
                if (s_stats.uart_rx_framing_errors != swo_baseline.uart_rx_framing_errors)
                    swo.flags |= SWO_FRAMING;
                if (s_uart_rx_dma_fault)
                    swo.flags |= SWO_DMA_ERROR;
                if (op == SWO_STOP) {
                    swo_halt_rx_dma();
                    swo.state = 2;
                }
            }
            available = swo.end - from;
            if (available > CDC_UART_RX_DMA_BUFFER_SIZE) {
                swo.flags |= SWO_GAP;
                available = 0;
            }
            if (op == SWO_READ && available) {
                const uint32_t limit = cap - SWO_HEADER;
                uart_unlock(irq);
                n = swo_copy(s_uart_rx_dma_buffer, CDC_UART_RX_DMA_BUFFER_SIZE, from, available, out + SWO_HEADER,
                             limit < SWO_MAX_CHUNK ? limit : SWO_MAX_CHUNK);
                const uint32_t saved = uart_lock();
                s_uart_rx_consumed_bytes += n;
                if (swo.state == 1)
                    uart_rx_dma_rearm();
                uart_unlock(saved);
                goto header;
            }
        }
    }
done:
    uart_unlock(irq);
    if (status != PROBER_STATUS_OK)
        return status;
header:
    out[0] = 1;
    out[1] = op;
    out[2] = swo.flags | (op == SWO_CAPS ? SWO_CAPS_RATES : 0U);
    out[3] = swo.state;
    probex_store_le32(out + 4, swo.id);
    probex_store_le32(out + 8, op == SWO_CAPS ? SWO_MAX_BAUD : swo.baud);
    probex_store_le32(out + 12, from - swo.first);
    probex_store_le32(out + 16, available - n);
    probex_store_le32(out + 20, CDC_UART_RX_DMA_BUFFER_SIZE);
    *len = (uint16_t)(SWO_HEADER + n);
    return PROBER_STATUS_OK;
}
