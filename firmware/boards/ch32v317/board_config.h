/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#define CH32_USB_PRODUCT       "ProbeX CH32V317"
#define CH32_USB_SERIAL_PREFIX "PX317-"

/* Target RVSWD / SDI pins: PC0 (SWDIO), PC2 (SWCLK) */
#define WCH_GPIO      GPIOC
#define WCH_GPIO_CFG  (GPIOC->CFGLR)
#define WCH_IO_PIN    0U
#define WCH_CLK_PIN   2U
#define WCH_IO_SHIFT  0U
#define WCH_CLK_SHIFT 8U

/* CDC UART bridge: USART2 on PA2 (TX) / PA3 (RX), DMA1 Ch6 (RX) / Ch7 (TX) */
#define CDC_USART     USART2
#define CDC_USART_CLK RCC_APB1Periph_USART2
#define CDC_GPIO      GPIOA
#define CDC_GPIO_CLK  RCC_APB2Periph_GPIOA
#define CDC_TX_PIN    GPIO_Pin_2
#define CDC_RX_PIN    GPIO_Pin_3
#define CDC_DMA_RX    DMA1_Channel6
#define CDC_DMA_TX    DMA1_Channel7
#define CDC_RX_CGIF   DMA_CGIF6
#define CDC_RX_TCIF   DMA_TCIF6
#define CDC_RX_CTCIF  DMA_CTCIF6
#define CDC_RX_TEIF   DMA_TEIF6
#define CDC_TX_CGIF   DMA_CGIF7
#define CDC_TX_TCIF   DMA_TCIF7
#define CDC_TX_TEIF   DMA_TEIF7
