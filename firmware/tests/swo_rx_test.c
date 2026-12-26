/* SPDX-License-Identifier: BSD-3-Clause
 * Host-side test, real capture commands with deterministic UART and DMA. */
#include "swo.h"
#include <assert.h>
#include <stdio.h>
enum { CDC_UART_RX_DMA_BUFFER_SIZE=8192, status_success=0, UART_LCR_DLAB_MASK=128,
       TARGET_UART_CLOCK=1 };
typedef struct { unsigned uart_rx_overrun_errors, uart_rx_framing_errors; } cdc_uart_bridge_stats_t;
static cdc_uart_bridge_stats_t s_stats;
struct cdc_line_coding { unsigned dwDTERate, bDataBits; };
static struct cdc_line_coding s_active_line_coding={115200,8};
static struct { unsigned LCR,DLL,DLM,OSCR; } uart;
#define TARGET_UART (&uart)
#define UART_OSCR_OSC_GET(n) (n)
static unsigned clock_get_frequency(unsigned c){assert(c==1);return 96000000;}
static bool s_dtr,s_uart_tx_dma_active,s_uart_rx_loan_length,s_uart_rx_dma_fault;
static bool s_uart_rx_discard_pending,s_session_reset_requested,s_uart_dma_polled;
static bool pin,locked,unstable;
static unsigned s_uart_rx_consumed_bytes,produced,baud,polled;
static uint8_t s_uart_rx_dma_buffer[CDC_UART_RX_DMA_BUFFER_SIZE];
static unsigned uart_lock(void){assert(!locked);locked=true;return 1;}
static void uart_unlock(unsigned v){assert(locked&&v==1);locked=false;}
static void uart_collect_line_errors(void){}
static void cdc_uart_dma_isr(void){polled++;}
static void uart_rx_dma_rearm(void){assert(locked);}
static void cdc_uart_bridge_reset(void){s_session_reset_requested=true;}
static void probex_board_cdc_set_dtr(bool dtr){assert(!pin&&dtr==s_dtr);}
static int uart_configure(const struct cdc_line_coding* c){
    assert(c->bDataBits==8);
    baud=c->dwDTERate;uart.OSCR=16;uart.DLL=6000000/baud;return 0;
}
bool probex_board_swo_rx(bool enable){pin=enable;return true;}
static bool uart_rx_produced_bytes(uint32_t* pos){*pos=produced;return !unstable;}
#include "../ports/hpm/swo_rx.inc"
static uint8_t out[SWO_HEADER+SWO_MAX_CHUNK];
static uint16_t len;
static unsigned command(unsigned op,unsigned arg){
    unsigned rc=probex_swo_command(op,arg,out,sizeof(out),&len);
    assert(!locked);
    if(!rc)assert(out[0]==1&&out[1]==op&&probex_load_le32(out+20)==8192);
    return rc;
}
int main(void){
    assert(!command(SWO_CAPS,0)&&!pin&&probex_load_le32(out+8)==8000000);
    assert(command(SWO_START,0)==PROBER_STATUS_INVALID_ARGUMENT);
    s_dtr=true;
    assert(command(SWO_START,2000000)==PROBER_STATUS_BUSY&&!pin);
    s_dtr=false;produced=UINT32_MAX-512;
    assert(!command(SWO_START,2000000)&&pin&&probex_load_le32(out+8)==2000000);
    unsigned id=probex_load_le32(out+4);
    assert(id&&command(SWO_READ,id+1)==PROBER_STATUS_INVALID_STATE);
    assert(!command(SWO_READ,id)&&len==24);
    unsigned consumed=0;
    s_uart_dma_polled=true;
    for(unsigned block=0;block<2048;block++){
        for(unsigned i=0;i<8192;i++){
            s_uart_rx_dma_buffer[produced++&8191]=(uint8_t)(i+block);
        }
        unstable=true;
        assert(command(SWO_READ,id)==PROBER_STATUS_BUSY);
        unstable=false;
        assert(!command(SWO_STATUS,id)&&probex_load_le32(out+16)==8192);
        if(block==2047){assert(!command(SWO_STOP,id)&&out[3]==2);produced+=5;}
        for(unsigned part=0;part<2;part++){
            assert(!command(SWO_READ,id)&&len==sizeof(out)&&!out[2]);
            assert(probex_load_le32(out+12)==consumed&&probex_load_le32(out+16)==4096*(1-part));
            for(unsigned i=0;i<4096;i++)assert(out[SWO_HEADER+i]==(uint8_t)(i+block));
            consumed+=4096;
        }
    }
    assert(polled&&!command(SWO_READ,id)&&len==24);
    assert(!command(SWO_RELEASE,id)&&!pin&&baud==115200);
    assert(command(SWO_START,2000000)==PROBER_STATUS_BUSY);
    s_session_reset_requested=false; /* foreground CDC reset completed */
    assert(!command(SWO_START,2000000)&&swo.id!=id);
    ++s_stats.uart_rx_overrun_errors;
    ++s_stats.uart_rx_framing_errors;
    s_uart_rx_dma_fault=true;
    assert(!command(SWO_STATUS,swo.id)&&out[2]==7);
    probex_swo_reset();assert(s_session_reset_requested);
    swo_release();assert(!pin&&baud==115200&&!swo.state);
    puts("PASS SWO DMA model: 16 MiB, ring and uint32 wrap, BUSY, frozen tail, errors, reset and CDC restore");
}
