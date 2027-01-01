/* SPDX-License-Identifier: BSD-3-Clause */
/* Independent startup and D8C vector table for CH32V30x ProbeX applications. */

    .section .init,"ax",@progbits
    .global _start
    .align 1
_start:
    .option push
    .option norvc
    j handle_reset
#ifdef PROBEX_BOARD_WCHLINKE
    /* Pad to exact offset 0x38 so _vector_base[6..7] land at +0x50/+0x54. */
    .rept 13
    .word 0
    .endr
#else
    /* Linker-computed image length and bitwise complement for CH32V317 IAP validation. */
    .word _image_size
    .word _image_size_inv
#endif
    .option pop

    .section .vector,"ax",@progbits
    .global _vector_base
    .align 1
_vector_base:
    .option push
    .option norvc
    .word _start
    .word 0
    .word NMI_Handler
    .word HardFault_Handler
    .word 0
    .word Ecall_M_Mode_Handler
#ifdef PROBEX_BOARD_WCHLINKE
    .word 0x12345678        /* +0x50: Factory IAP BL magic word 0 */
    .word 0x39373533        /* +0x54: Factory IAP BL magic word 1 */
#else
    .word 0
    .word 0
#endif
    .word Ecall_U_Mode_Handler
    .word Break_Point_Handler
    .word 0
    .word 0
    .word SysTick_Handler
    .word 0
    .word SW_Handler
    .word 0
    /* External Interrupts (IRQ 16..103, CH32V30x_D8C) */
    .word WWDG_IRQHandler
    .word PVD_IRQHandler
    .word TAMPER_IRQHandler
    .word RTC_IRQHandler
    .word FLASH_IRQHandler
    .word RCC_IRQHandler
    .word EXTI0_IRQHandler
    .word EXTI1_IRQHandler
    .word EXTI2_IRQHandler
    .word EXTI3_IRQHandler
    .word EXTI4_IRQHandler
    .word DMA1_Channel1_IRQHandler
    .word DMA1_Channel2_IRQHandler
    .word DMA1_Channel3_IRQHandler
    .word DMA1_Channel4_IRQHandler
    .word DMA1_Channel5_IRQHandler
    .word DMA1_Channel6_IRQHandler
    .word DMA1_Channel7_IRQHandler
    .word ADC1_2_IRQHandler
    .word USB_HP_CAN1_TX_IRQHandler
    .word USB_LP_CAN1_RX0_IRQHandler
    .word CAN1_RX1_IRQHandler
    .word CAN1_SCE_IRQHandler
    .word EXTI9_5_IRQHandler
    .word TIM1_BRK_IRQHandler
    .word TIM1_UP_IRQHandler
    .word TIM1_TRG_COM_IRQHandler
    .word TIM1_CC_IRQHandler
    .word TIM2_IRQHandler
    .word TIM3_IRQHandler
    .word TIM4_IRQHandler
    .word I2C1_EV_IRQHandler
    .word I2C1_ER_IRQHandler
    .word I2C2_EV_IRQHandler
    .word I2C2_ER_IRQHandler
    .word SPI1_IRQHandler
    .word SPI2_IRQHandler
    .word USART1_IRQHandler
    .word USART2_IRQHandler
    .word USART3_IRQHandler
    .word EXTI15_10_IRQHandler
    .word RTCAlarm_IRQHandler
    .word USBWakeUp_IRQHandler
    .word TIM8_BRK_IRQHandler
    .word TIM8_UP_IRQHandler
    .word TIM8_TRG_COM_IRQHandler
    .word TIM8_CC_IRQHandler
    .word RNG_IRQHandler
    .word 0
    .word SDIO_IRQHandler
    .word TIM5_IRQHandler
    .word SPI3_IRQHandler
    .word UART4_IRQHandler
    .word UART5_IRQHandler
    .word TIM6_IRQHandler
    .word TIM7_IRQHandler
    .word DMA2_Channel1_IRQHandler
    .word DMA2_Channel2_IRQHandler
    .word DMA2_Channel3_IRQHandler
    .word DMA2_Channel4_IRQHandler
    .word DMA2_Channel5_IRQHandler
    .word ETH_IRQHandler
    .word ETH_WKUP_IRQHandler
    .word CAN2_TX_IRQHandler
    .word CAN2_RX0_IRQHandler
    .word CAN2_RX1_IRQHandler
    .word CAN2_SCE_IRQHandler
    .word USBFS_IRQHandler
    .word USBHSWakeup_IRQHandler
    .word USBHS_IRQHandler
    .word DVP_IRQHandler
    .word UART6_IRQHandler
    .word UART7_IRQHandler
    .word UART8_IRQHandler
    .word TIM9_BRK_IRQHandler
    .word TIM9_UP_IRQHandler
    .word TIM9_TRG_COM_IRQHandler
    .word TIM9_CC_IRQHandler
    .word TIM10_BRK_IRQHandler
    .word TIM10_UP_IRQHandler
    .word TIM10_TRG_COM_IRQHandler
    .word TIM10_CC_IRQHandler
    .word DMA2_Channel6_IRQHandler
    .word DMA2_Channel7_IRQHandler
    .word DMA2_Channel8_IRQHandler
    .word DMA2_Channel9_IRQHandler
    .word DMA2_Channel10_IRQHandler
    .word DMA2_Channel11_IRQHandler
    .option pop

    .section .text.vector_handler,"ax",@progbits
    .weak NMI_Handler
    .weak HardFault_Handler
    .weak Ecall_M_Mode_Handler
    .weak Ecall_U_Mode_Handler
    .weak Break_Point_Handler
    .weak SysTick_Handler
    .weak SW_Handler
    .weak WWDG_IRQHandler
    .weak PVD_IRQHandler
    .weak TAMPER_IRQHandler
    .weak RTC_IRQHandler
    .weak FLASH_IRQHandler
    .weak RCC_IRQHandler
    .weak EXTI0_IRQHandler
    .weak EXTI1_IRQHandler
    .weak EXTI2_IRQHandler
    .weak EXTI3_IRQHandler
    .weak EXTI4_IRQHandler
    .weak DMA1_Channel1_IRQHandler
    .weak DMA1_Channel2_IRQHandler
    .weak DMA1_Channel3_IRQHandler
    .weak DMA1_Channel4_IRQHandler
    .weak DMA1_Channel5_IRQHandler
    .weak DMA1_Channel6_IRQHandler
    .weak DMA1_Channel7_IRQHandler
    .weak ADC1_2_IRQHandler
    .weak USB_HP_CAN1_TX_IRQHandler
    .weak USB_LP_CAN1_RX0_IRQHandler
    .weak CAN1_RX1_IRQHandler
    .weak CAN1_SCE_IRQHandler
    .weak EXTI9_5_IRQHandler
    .weak TIM1_BRK_IRQHandler
    .weak TIM1_UP_IRQHandler
    .weak TIM1_TRG_COM_IRQHandler
    .weak TIM1_CC_IRQHandler
    .weak TIM2_IRQHandler
    .weak TIM3_IRQHandler
    .weak TIM4_IRQHandler
    .weak I2C1_EV_IRQHandler
    .weak I2C1_ER_IRQHandler
    .weak I2C2_EV_IRQHandler
    .weak I2C2_ER_IRQHandler
    .weak SPI1_IRQHandler
    .weak SPI2_IRQHandler
    .weak USART1_IRQHandler
    .weak USART2_IRQHandler
    .weak USART3_IRQHandler
    .weak EXTI15_10_IRQHandler
    .weak RTCAlarm_IRQHandler
    .weak USBWakeUp_IRQHandler
    .weak TIM8_BRK_IRQHandler
    .weak TIM8_UP_IRQHandler
    .weak TIM8_TRG_COM_IRQHandler
    .weak TIM8_CC_IRQHandler
    .weak RNG_IRQHandler
    .weak SDIO_IRQHandler
    .weak TIM5_IRQHandler
    .weak SPI3_IRQHandler
    .weak UART4_IRQHandler
    .weak UART5_IRQHandler
    .weak TIM6_IRQHandler
    .weak TIM7_IRQHandler
    .weak DMA2_Channel1_IRQHandler
    .weak DMA2_Channel2_IRQHandler
    .weak DMA2_Channel3_IRQHandler
    .weak DMA2_Channel4_IRQHandler
    .weak DMA2_Channel5_IRQHandler
    .weak ETH_IRQHandler
    .weak ETH_WKUP_IRQHandler
    .weak CAN2_TX_IRQHandler
    .weak CAN2_RX0_IRQHandler
    .weak CAN2_RX1_IRQHandler
    .weak CAN2_SCE_IRQHandler
    .weak USBFS_IRQHandler
    .weak USBHSWakeup_IRQHandler
    .weak USBHS_IRQHandler
    .weak DVP_IRQHandler
    .weak UART6_IRQHandler
    .weak UART7_IRQHandler
    .weak UART8_IRQHandler
    .weak TIM9_BRK_IRQHandler
    .weak TIM9_UP_IRQHandler
    .weak TIM9_TRG_COM_IRQHandler
    .weak TIM9_CC_IRQHandler
    .weak TIM10_BRK_IRQHandler
    .weak TIM10_UP_IRQHandler
    .weak TIM10_TRG_COM_IRQHandler
    .weak TIM10_CC_IRQHandler
    .weak DMA2_Channel6_IRQHandler
    .weak DMA2_Channel7_IRQHandler
    .weak DMA2_Channel8_IRQHandler
    .weak DMA2_Channel9_IRQHandler
    .weak DMA2_Channel10_IRQHandler
    .weak DMA2_Channel11_IRQHandler

NMI_Handler:
HardFault_Handler:
Ecall_M_Mode_Handler:
Ecall_U_Mode_Handler:
Break_Point_Handler:
SysTick_Handler:
SW_Handler:
WWDG_IRQHandler:
PVD_IRQHandler:
TAMPER_IRQHandler:
RTC_IRQHandler:
FLASH_IRQHandler:
RCC_IRQHandler:
EXTI0_IRQHandler:
EXTI1_IRQHandler:
EXTI2_IRQHandler:
EXTI3_IRQHandler:
EXTI4_IRQHandler:
DMA1_Channel1_IRQHandler:
DMA1_Channel2_IRQHandler:
DMA1_Channel3_IRQHandler:
DMA1_Channel4_IRQHandler:
DMA1_Channel5_IRQHandler:
DMA1_Channel6_IRQHandler:
DMA1_Channel7_IRQHandler:
ADC1_2_IRQHandler:
USB_HP_CAN1_TX_IRQHandler:
USB_LP_CAN1_RX0_IRQHandler:
CAN1_RX1_IRQHandler:
CAN1_SCE_IRQHandler:
EXTI9_5_IRQHandler:
TIM1_BRK_IRQHandler:
TIM1_UP_IRQHandler:
TIM1_TRG_COM_IRQHandler:
TIM1_CC_IRQHandler:
TIM2_IRQHandler:
TIM3_IRQHandler:
TIM4_IRQHandler:
I2C1_EV_IRQHandler:
I2C1_ER_IRQHandler:
I2C2_EV_IRQHandler:
I2C2_ER_IRQHandler:
SPI1_IRQHandler:
SPI2_IRQHandler:
USART1_IRQHandler:
USART2_IRQHandler:
USART3_IRQHandler:
EXTI15_10_IRQHandler:
RTCAlarm_IRQHandler:
USBWakeUp_IRQHandler:
TIM8_BRK_IRQHandler:
TIM8_UP_IRQHandler:
TIM8_TRG_COM_IRQHandler:
TIM8_CC_IRQHandler:
RNG_IRQHandler:
SDIO_IRQHandler:
TIM5_IRQHandler:
SPI3_IRQHandler:
UART4_IRQHandler:
UART5_IRQHandler:
TIM6_IRQHandler:
TIM7_IRQHandler:
DMA2_Channel1_IRQHandler:
DMA2_Channel2_IRQHandler:
DMA2_Channel3_IRQHandler:
DMA2_Channel4_IRQHandler:
DMA2_Channel5_IRQHandler:
ETH_IRQHandler:
ETH_WKUP_IRQHandler:
CAN2_TX_IRQHandler:
CAN2_RX0_IRQHandler:
CAN2_RX1_IRQHandler:
CAN2_SCE_IRQHandler:
USBFS_IRQHandler:
USBHSWakeup_IRQHandler:
USBHS_IRQHandler:
DVP_IRQHandler:
UART6_IRQHandler:
UART7_IRQHandler:
UART8_IRQHandler:
TIM9_BRK_IRQHandler:
TIM9_UP_IRQHandler:
TIM9_TRG_COM_IRQHandler:
TIM9_CC_IRQHandler:
TIM10_BRK_IRQHandler:
TIM10_UP_IRQHandler:
TIM10_TRG_COM_IRQHandler:
TIM10_CC_IRQHandler:
DMA2_Channel6_IRQHandler:
DMA2_Channel7_IRQHandler:
DMA2_Channel8_IRQHandler:
DMA2_Channel9_IRQHandler:
DMA2_Channel10_IRQHandler:
DMA2_Channel11_IRQHandler:
1:
    j 1b

    .section .text.handle_reset,"ax",@progbits
    .weak handle_reset
    .align 1
handle_reset:
#ifdef PROBEX_BOARD_WCHLINKE
    /* Factory BL jumps to zero-alias 0x00002000 from Software_IRQHandler.
     * Switch PC to physical 0x0800xxxx before any PC-relative la/auipc,
     * and disable/clear all PFIC interrupts left active by the BL. */
    .option push
    .option norvc
    .option norelax
    lui t0, %hi(0f)
    addi t0, t0, %lo(0f)
    jr t0
0:
    li t0, 0xE000E000
    li t1, -1
    sw t1, 0x180(t0)
    sw t1, 0x184(t0)
    sw t1, 0x188(t0)
    sw t1, 0x18C(t0)
    sw t1, 0x280(t0)
    sw t1, 0x284(t0)
    sw t1, 0x288(t0)
    sw t1, 0x28C(t0)
    .option pop
#endif
    .option push
    .option norelax
    la gp, __global_pointer$
    .option pop

    la sp, _eusrstack

    /* Copy .data from Flash LMA to SRAM VMA */
    la a0, _data_lma
    la a1, _data_vma
    la a2, _edata
    bgeu a1, a2, 2f
1:
    lw t0, (a0)
    sw t0, (a1)
    addi a0, a0, 4
    addi a1, a1, 4
    bltu a1, a2, 1b
2:
    /* Clear .bss */
    la a0, _sbss
    la a1, _ebss
    bgeu a0, a1, 2f
1:
    sw zero, (a0)
    addi a0, a0, 4
    bltu a0, a1, 1b
2:
    /* Enable pipelining and branch prediction */
    li t0, 0x1f
    csrw 0xbc0, t0
    /* Enable interrupt nesting and hardware stack */
    li t0, 0x0b
    csrw 0x804, t0
    /* Enable FPU and global interrupts; mret enters user mode */
    li t0, 0x6088
    csrw mstatus, t0
    /* Vectored table mode with absolute handler addresses */
    la t0, _vector_base
    ori t0, t0, 3
    csrw mtvec, t0

    jal SystemInit
    la t0, main
    csrw mepc, t0
    mret
