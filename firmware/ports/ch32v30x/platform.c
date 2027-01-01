/* SPDX-License-Identifier: BSD-3-Clause */
#include "ch32v30x.h"
#include "platform.h"

void log_text(const char *s)
{
#ifdef PROBEX_BOARD_WCHLINKE
    (void)s;
#else
    while (*s) {
        while (!USART_GetFlagStatus(USART1, USART_FLAG_TXE)) {
        }
        USART_SendData(USART1, *s++);
    }
    while (!USART_GetFlagStatus(USART1, USART_FLAG_TC)) {
    }
#endif
}
bool platform_init(void)
{
#ifdef PROBEX_BOARD_WCHLINKE
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_AFIO | RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOB | RCC_APB2Periph_GPIOC,
                           ENABLE);
    GPIO_PinRemapConfig(GPIO_Remap_SWJ_Disable, ENABLE);
    GPIO_InitTypeDef pin = {GPIO_Pin_13 | GPIO_Pin_14, GPIO_Speed_50MHz, GPIO_Mode_IN_FLOATING};
    GPIO_Init(GPIOA, &pin);
    return layout_matches(*(volatile uint32_t *)0x1ffff704, FLASH->OBR);
#else
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOC | RCC_APB2Periph_USART1, ENABLE);
    GPIO_InitTypeDef pin = {GPIO_Pin_0 | GPIO_Pin_2, GPIO_Speed_50MHz, GPIO_Mode_IN_FLOATING};
    GPIO_Init(GPIOC, &pin);
    pin.GPIO_Pin = GPIO_Pin_9;
    pin.GPIO_Mode = GPIO_Mode_AF_PP;
    GPIO_Init(GPIOA, &pin);
    USART_InitTypeDef uart;
    USART_StructInit(&uart);
    uart.USART_BaudRate = 115200;
    uart.USART_Mode = USART_Mode_Tx;
    USART_Init(USART1, &uart);
    USART_Cmd(USART1, ENABLE);
    uint32_t obr = FLASH->OBR, mode = (obr >> 7) & 7;
    char hex[9] = {0};
    for (unsigned i = 0; i < 8; i++)
        hex[7 - i] = "0123456789ABCDEF"[(obr >> (4 * i)) & 15];
    log_text("OBR=");
    log_text(hex);
    log_text(" RAM_CODE_MOD=");
    char bits[] = {48 + (mode >> 2), 48 + ((mode >> 1) & 1), 48 + (mode & 1), 0};
    log_text(bits);
    if (!layout_matches(*(volatile uint32_t *)0x1ffff704, obr)) {
        log_text(" layout mismatch\r\n");
        return false;
    }
    log_text(" CODE=224K SRAM=96K\r\n");
    return true;
#endif
}
bool platform_has_hse(void)
{
    /* Use the source selected at boot, even if HSE starts late. */
    return (RCC->CFGR0 & RCC_PLLSRC) == RCC_PLLSRC_HSE;
}

void usb_dc_low_level_init(void)
{
    RCC_USBCLK48MConfig(RCC_USBCLK48MCLKSource_USBPHY);
    RCC_USBHSPLLCLKConfig(platform_has_hse() ? RCC_HSBHSPLLCLKSource_HSE : RCC_HSBHSPLLCLKSource_HSI);
    RCC_USBHSConfig(RCC_USBPLL_Div2);
    RCC_USBHSPLLCKREFCLKConfig(RCC_USBHSPLLCKREFCLK_4M);
    RCC_USBHSPHYPLLALIVEcmd(ENABLE);
    RCC_AHBPeriphClockCmd(RCC_AHBPeriph_USBHS, ENABLE);
    NVIC_EnableIRQ(USBHS_IRQn);
}
