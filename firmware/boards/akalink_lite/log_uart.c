// SPDX-License-Identifier: BSD-3-Clause
/* J103.17 is receive-only. UART3 DMA runs independently of the JTAG pins.
 * USB owns a separate staging buffer until completion, even if DTR drops. */
#include "cdc_uart_bridge.h"
#include "board.h"
#include "board_pins.h"
#include "hpm_dmav2_drv.h"
#include "hpm_dmamux_drv.h"
#include "hpm_uart_clock.h"
#include "hpm_board_hw.h"
#include "uart_rx_span.h"
#include "probex_memory.h"
#include "probex_pal.h"
#include "probex_usb.h"

/* UART3 uses non-cacheable DLM via the system address alias. Keep AHB SRAM
 * available for UART2/SWO and the paced capture slots. */
enum { log_channel = 2, ring_size = 2048, packet_size = PROBER_USB_BULK_PACKET_SIZE_HS };
_Static_assert(log_channel != PROBER_BOARD_CDC_UART_RX_DMA_CHANNEL &&
               log_channel != PROBER_BOARD_CDC_UART_TX_DMA_CHANNEL, "UART DMA channel collision");
static PROBER_NONCACHEABLE_BSS(4) USB_MEM_ALIGNX uint8_t ring[ring_size];
static PROBER_NONCACHEABLE_BSS(4) USB_MEM_ALIGNX uint8_t packet[packet_size];
static PROBER_NONCACHEABLE_BSS(4) USB_MEM_ALIGNX uint8_t discard[packet_size];
static struct cdc_line_coding requested = { .dwDTERate = 115200U, .bDataBits = 8U };
static struct cdc_line_coding active;
static volatile bool dtr, in_busy, out_busy, change, restart;
static bool running;
static uint32_t completed, consumed, span, dma_ctrl;
_Static_assert((ring_size & (ring_size - 1U)) == 0U, "DMA ring must be a power of two");

static void transfer_complete(uint8_t bus, uint8_t ep, uint32_t length)
{
    (void)bus;
    (void)length;
    if (ep == PROBER_USB_LOG_IN_EP)
        in_busy = false;
    else
        out_busy = false;
}

void log_uart_register(uint8_t busid)
{
    static struct usbd_interface control, data;
    static struct usbd_endpoint in = { .ep_addr = PROBER_USB_LOG_IN_EP, .ep_cb = transfer_complete };
    static struct usbd_endpoint out = { .ep_addr = PROBER_USB_LOG_OUT_EP, .ep_cb = transfer_complete };
    usbd_add_interface(busid, usbd_cdc_acm_init_intf(busid, &control));
    usbd_add_interface(busid, usbd_cdc_acm_init_intf(busid, &data));
    usbd_add_endpoint(busid, &out);
    usbd_add_endpoint(busid, &in);
    clock_add_to_group(clock_uart3, 0U);
    HPM_IOC->PAD[IOC_PAD_PB14].FUNC_CTL = IOC_PB14_FUNC_CTL_UART3_RXD;
    dmamux_config(HPM_DMAMUX, DMA_SOC_CHN_TO_DMAMUX_CHN(HPM_HDMA, log_channel),
                  HPM_DMA_SRC_UART3_RX, true);
}

void log_uart_set_coding(const struct cdc_line_coding *coding)
{
    if (cdc_line_coding_valid(coding) && !cdc_line_coding_equal(&requested, coding)) {
        requested = *coding;
        change = true;
    }
}

void log_uart_get_coding(struct cdc_line_coding *coding)
{
    *coding = requested;
}

void log_uart_set_dtr(bool enabled)
{
    if (!enabled)
        restart = true;
    dtr = enabled;
}

void log_uart_reset_transfers(void)
{
    /* Called only after the USB controller has drained the previous session. */
    in_busy = out_busy = false;
    restart = true;
}

static __attribute__((noinline)) bool start_rx(const struct cdc_line_coding *coding)
{
    static const clk_src_t sources[] = {
        clk_src_pll0_clk0, clk_src_pll0_clk1, clk_src_pll0_clk2, clk_src_osc24m,
    };
    if (probex_hpm_select_uart_clock(clock_uart3, sources, sizeof(sources) / sizeof(sources[0]),
                                     coding->dwDTERate) != status_success)
        return false;
    uart_config_t config = {0};
    uart_default_config(HPM_UART3, &config);
    config.src_freq_in_hz = clock_get_frequency(clock_uart3);
    config.baudrate = coding->dwDTERate;
    config.word_length = coding->bDataBits - 5U;
    config.parity = coding->bParityType;
    config.num_of_stop_bits = coding->bCharFormat;
    config.fifo_enable = config.dma_enable = true;
    config.rx_fifo_level = uart_rx_fifo_trg_not_empty;
    if (uart_init(HPM_UART3, &config) != status_success)
        return false;
    uart_reset_rx_fifo(HPM_UART3);
    dma_handshake_config_t rx = {
        .ch_index = log_channel, .src = (uint32_t)&HPM_UART3->RBR, .src_fixed = true,
        .dst = core_local_mem_to_sys_address(BOARD_RUNNING_CORE, (uint32_t)ring),
        .data_width = DMA_TRANSFER_WIDTH_BYTE, .size_in_byte = ring_size,
        .interrupt_mask = DMA_INTERRUPT_MASK_ALL,
    };
    dma_clear_transfer_status(HPM_HDMA, log_channel);
    if (dma_setup_handshake(HPM_HDMA, &rx, false) != status_success)
        return false;
    dma_ctrl = HPM_HDMA->CHCTRL[log_channel].CTRL;
    completed = consumed = 0U;
    span = ring_size;
    HPM_HDMA->CHCTRL[log_channel].CTRL = dma_ctrl | DMAV2_CHCTRL_CTRL_ENABLE_MASK;
    return true;
}

/* Clock and line configuration run only outside timed transfers. */
static __attribute__((noinline)) void restart_rx(void)
{
    const uint32_t key = probex_pal_usb_irq_lock();
    const struct cdc_line_coding next = requested;
    change = restart = false;
    probex_pal_usb_irq_unlock(key);
    /* Clock selection can be slow. Never run it in the USB IRQ. */
    running = start_rx(&next);
    if (running) {
        active = next;
    } else {
        const uint32_t lock = probex_pal_usb_irq_lock();
        if (!change) {
            requested = active.dwDTERate ? active :
                (struct cdc_line_coding){ .dwDTERate = 115200U, .bDataBits = 8U };
        }
        probex_pal_usb_irq_unlock(lock);
    }
}

/* Poll only this DMA channel. The shared CDC interrupt owns channels 0 and 1. */
static bool poll_rx(uint32_t *produced)
{
    if (span) {
        const uint32_t status = dma_check_transfer_status(HPM_HDMA, log_channel);
        if (status & (DMA_CHANNEL_STATUS_ERROR | DMA_CHANNEL_STATUS_ABORT))
            return false;
        if (status & DMA_CHANNEL_STATUS_TC) {
            completed += span;
            span = 0U;
        }
    }
    if (!span) {
        span = uart_rx_span(ring_size, completed, consumed);
        if (span) {
            const uint32_t offset = completed % ring_size;
            HPM_HDMA->CHCTRL[log_channel].DSTADDR =
                core_local_mem_to_sys_address(BOARD_RUNNING_CORE, (uint32_t)(ring + offset));
            HPM_HDMA->CHCTRL[log_channel].TRANSIZE = span;
            HPM_HDMA->CHCTRL[log_channel].CTRL = dma_ctrl | DMAV2_CHCTRL_CTRL_ENABLE_MASK;
        }
    }
    const uint32_t remaining = span ? dma_get_remaining_transfer_size(HPM_HDMA, log_channel) : 0U;
    if (remaining > span)
        return false;
    *produced = completed + span - remaining;
    return true;
}

PROBER_DEBUG_RAMFUNC
void log_uart_poll(bool valid_voltage)
{
    const uint8_t bus = PROBER_USB_BUS_ID;
    if (running && (!probex_usb_is_configured() || !dtr || !valid_voltage || change || restart)) {
        dma_disable_channel(HPM_HDMA, log_channel);
        running = false;
    }
    if (!probex_usb_is_configured() || probex_pal_usb_link_event_pending())
        return;

    if (!running && dtr && valid_voltage && !probex_hpm_sampling_irq_active() &&
        !probex_pal_usb_irq_deferred()) {
        restart_rx();
        return;
    }
    uint32_t produced = 0U;
    if (running && !poll_rx(&produced)) {
        dma_disable_channel(HPM_HDMA, log_channel);
        running = false;
        return;
    }
    if (!probex_pal_usb_prime_ready() || (out_busy && (!running || in_busy || produced == consumed)))
        return;
    const uint32_t key = probex_pal_usb_irq_lock();
    if (probex_usb_is_configured() && !probex_pal_usb_link_event_pending()) {
        if (!out_busy) {
            out_busy = true;
            if (usbd_ep_start_read(bus, PROBER_USB_LOG_OUT_EP, discard, sizeof(discard)) < 0)
                out_busy = false;
        }
        if (running && dtr && !change && !restart && !in_busy) {
            const uint32_t tail = consumed % ring_size;
            uint32_t n = produced - consumed;
            if (n > ring_size - tail)
                n = ring_size - tail;
            /* End each write on a short packet at either negotiated speed. */
            if (n >= packet_size)
                n = packet_size - 1U;
            if (n && !(n % 64U))
                --n;
            if (n) {
                __asm__ volatile("fence iorw, iorw" ::: "memory");
                probex_memcpy(packet, ring + tail, n);
                in_busy = true;
                if (usbd_ep_start_write(bus, PROBER_USB_LOG_IN_EP, packet, n) < 0)
                    in_busy = false;
                else
                    consumed += n;
            }
        }
    }
    probex_pal_usb_irq_unlock(key);
}
