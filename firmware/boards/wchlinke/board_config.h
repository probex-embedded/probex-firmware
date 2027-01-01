/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#define CH32_USB_PRODUCT       "ProbeX WCH-LinkE"
#define CH32_USB_SERIAL_PREFIX "PXWLE-"

/* Target RVSWD / SDI pins: PA13 (SWDIO), PA14 (SWCLK), with SWJ disabled */
#define WCH_GPIO      GPIOA
#define WCH_GPIO_CFG  (GPIOA->CFGHR)
#define WCH_IO_PIN    13U
#define WCH_CLK_PIN   14U
#define WCH_IO_SHIFT  20U
#define WCH_CLK_SHIFT 24U

/* CDC UART bridge: USART3 on PB10 (TX) / PB11 (RX), DMA1 Ch3 (RX) / Ch2 (TX) */
#define CDC_USART     USART3
#define CDC_USART_CLK RCC_APB1Periph_USART3
#define CDC_GPIO      GPIOB
#define CDC_GPIO_CLK  RCC_APB2Periph_GPIOB
#define CDC_TX_PIN    GPIO_Pin_10
#define CDC_RX_PIN    GPIO_Pin_11
#define CDC_DMA_RX    DMA1_Channel3
#define CDC_DMA_TX    DMA1_Channel2
#define CDC_RX_CGIF   DMA_CGIF3
#define CDC_RX_TCIF   DMA_TCIF3
#define CDC_RX_CTCIF  DMA_CTCIF3
#define CDC_RX_TEIF   DMA_TEIF3
#define CDC_TX_CGIF   DMA_CGIF2
#define CDC_TX_TCIF   DMA_TCIF2
#define CDC_TX_TEIF   DMA_TEIF2
