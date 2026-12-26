/* SPDX-License-Identifier: BSD-3-Clause
 * The SWD session owns RX only. The ordinary CDC DMA engine remains the
 * sole producer, including across a wrap. No bytes are loaned to USB CDC. */
#include "swo.h"
extern bool probex_board_swo_rx(bool enable);
static swo_capture_t swo;
static cdc_uart_bridge_stats_t swo_baseline;

static void swo_release(void)
{
    if (!swo.state) return;
    probex_board_swo_rx(false);
    (void)uart_configure(&s_active_line_coding);
    swo.state=0;
    cdc_uart_bridge_reset();
    probex_board_cdc_set_dtr(s_dtr);
}

void probex_swo_reset(void)
{
    if (swo.state) cdc_uart_bridge_reset();
}

static uint32_t swo_baud(void)
{
    uint32_t lcr=TARGET_UART->LCR;
    TARGET_UART->LCR=lcr | UART_LCR_DLAB_MASK;
    uint32_t div=(TARGET_UART->DLL & 255U) | ((TARGET_UART->DLM & 255U)<<8);
    TARGET_UART->LCR=lcr;
    uint32_t osc=UART_OSCR_OSC_GET(TARGET_UART->OSCR);
    return div ? clock_get_frequency(TARGET_UART_CLOCK)/(div*(osc ? osc : 32U)) : 0U;
}

static probex_status_t swo_start(uint32_t baud)
{
    if (baud<10000U || baud>SWO_MAX_BAUD) return PROBER_STATUS_INVALID_ARGUMENT;
    if (swo.state || s_dtr || s_session_reset_requested || s_uart_tx_dma_active || s_uart_rx_loan_length || s_uart_rx_dma_fault)
        return PROBER_STATUS_BUSY;
    struct cdc_line_coding cfg={.dwDTERate=baud, .bDataBits=8};
    if (uart_configure(&cfg)!=status_success) {
        (void)uart_configure(&s_active_line_coding);
        return PROBER_STATUS_INVALID_ARGUMENT;
    }
    const uint32_t actual=swo_baud();
    uint32_t pos;
    if (!actual || !uart_rx_produced_bytes(&pos) || !probex_board_swo_rx(true)) {
        (void)uart_configure(&s_active_line_coding);
        return PROBER_STATUS_BUSY;
    }
    uint32_t id=swo.id+1U;
    swo=(swo_capture_t){.state=1,.baud=actual,.first=pos,.id=id?id:1U};
    s_uart_rx_consumed_bytes=pos;
    s_uart_rx_discard_pending=false;
#ifdef PROBEX_HSLINK_CDC_SERVICE_IRQ
    s_cdc_service_port_ready=false;
#endif
    uart_collect_line_errors();
    swo_baseline=s_stats;
    uart_rx_dma_rearm();
    return PROBER_STATUS_OK;
}

probex_status_t probex_swo_command(uint8_t op,uint32_t arg,uint8_t *out,uint32_t cap,uint16_t *len)
{
    if (cap<SWO_HEADER+1U) return PROBER_STATUS_OVERFLOW;
    if (op>SWO_RELEASE) return PROBER_STATUS_INVALID_ARGUMENT;
    if (s_uart_dma_polled) cdc_uart_dma_isr();
    const uint32_t irq=uart_lock();
    probex_status_t status=PROBER_STATUS_OK;
    uint32_t n=0,available=0;
    uint32_t from=s_uart_rx_consumed_bytes;
    if (op==SWO_START) {
        status=swo_start(arg);
        if (status!=PROBER_STATUS_OK) goto done;
        from=swo.first;
    } else if (op!=SWO_CAPS) {
        if (!swo.state || swo.id!=arg) {status=PROBER_STATUS_INVALID_STATE;goto done;}
        if (op==SWO_RELEASE) {
            swo_release();
        } else {
            if (swo.state==1) {
                if (!uart_rx_produced_bytes(&swo.end)) {status=PROBER_STATUS_BUSY;goto done;}
                uart_collect_line_errors();
                if (s_stats.uart_rx_overrun_errors!=swo_baseline.uart_rx_overrun_errors) swo.flags|=SWO_GAP;
                if (s_stats.uart_rx_framing_errors!=swo_baseline.uart_rx_framing_errors) swo.flags|=SWO_FRAMING;
                if (s_uart_rx_dma_fault) swo.flags|=SWO_DMA_ERROR;
                if (op==SWO_STOP) swo.state=2;
            }
            available=swo.end-from;
            if (available>CDC_UART_RX_DMA_BUFFER_SIZE) {swo.flags|=SWO_GAP;available=0;}
            if (op==SWO_READ && available) {
                const uint32_t limit=cap-SWO_HEADER;
                uart_unlock(irq);
                n=swo_copy(s_uart_rx_dma_buffer,CDC_UART_RX_DMA_BUFFER_SIZE,from,available,
                           out+SWO_HEADER,limit<SWO_MAX_CHUNK?limit:SWO_MAX_CHUNK);
                const uint32_t saved=uart_lock();
                s_uart_rx_consumed_bytes+=n;
                uart_rx_dma_rearm();
                uart_unlock(saved);
                goto header;
            }
        }
    }
done:
    uart_unlock(irq);
    if (status!=PROBER_STATUS_OK) return status;
header:
    out[0]=1;out[1]=op;out[2]=swo.flags;out[3]=swo.state;
    probex_store_le32(out+4,swo.id);
    probex_store_le32(out+8,op==SWO_CAPS?SWO_MAX_BAUD:swo.baud);
    probex_store_le32(out+12,from-swo.first);
    probex_store_le32(out+16,available-n);
    probex_store_le32(out+20,CDC_UART_RX_DMA_BUFFER_SIZE);
    *len=(uint16_t)(SWO_HEADER+n);
    return PROBER_STATUS_OK;
}
