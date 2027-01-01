/* SPDX-License-Identifier: BSD-3-Clause */
#include "ch32l103.h"
const uint32_t signature = 0x4c313033, version = 1;
volatile uint32_t counter;
volatile uint32_t scratch[64];
int main(void)
{
    RCC_PB2PeriphClockCmd(RCC_PB2Periph_GPIOA | RCC_PB2Periph_USART1, ENABLE);
    GPIO_InitTypeDef pin = {GPIO_Pin_9, GPIO_Speed_2MHz, GPIO_Mode_AF_PP};
    GPIO_Init(GPIOA, &pin);
    pin.GPIO_Pin = GPIO_Pin_10;
    pin.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(GPIOA, &pin);
    USART_InitTypeDef uart;
    USART_StructInit(&uart);
    uart.USART_BaudRate = 115200;
    USART_Init(USART1, &uart);
    USART_Cmd(USART1, ENABLE);
    for (;;) {
        counter++;
        if (USART_GetFlagStatus(USART1, USART_FLAG_RXNE)) {
            uint8_t b = USART_ReceiveData(USART1);
            while (!USART_GetFlagStatus(USART1, USART_FLAG_TXE)) {
            }
            USART_SendData(USART1, b);
        }
    }
}
