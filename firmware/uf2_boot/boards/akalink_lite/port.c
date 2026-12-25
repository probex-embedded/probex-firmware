// SPDX-License-Identifier: BSD-3-Clause
#include "port.h"
#include "board.h"

#include "hpm_gpio_drv.h"
#include "hpm_l1c_drv.h"
#include "hpm_romapi.h"
#include "update.h"

/* The SDK's EVK console and button share pins with J103. Leave them idle. */
void __wrap_uf2_board_init(void)
{
    board_init_usb_dp_dm_pins();
    board_init_clock();
    board_init_pmp();
    /* Leave board detection and J103.19 power control to the application. */
}

bool uf2_boot_ota_requested(void)
{
    /* Both boards expose PA10 on J101.1. Bias an open jumper low. */
    HPM_IOC->PAD[IOC_PAD_PA10].FUNC_CTL = IOC_PA10_FUNC_CTL_GPIO_A_10;
    HPM_IOC->PAD[IOC_PAD_PA10].PAD_CTL = IOC_PAD_PAD_CTL_HYS_SET(1U) |
        IOC_PAD_PAD_CTL_PE_SET(1U) | IOC_PAD_PAD_CTL_PS_SET(0U);
    gpio_set_pin_input(HPM_GPIO0, GPIO_DI_GPIOA, 10U);
    return gpio_read_pin(HPM_GPIO0, GPIO_DI_GPIOA, 10U) != 0U;
}

void uf2_boot_init_usb(void)
{
    board_init_usb(HPM_USB0);
}

/* TinyUF2 logs every sector via printf. There is no console on this board. */
int __wrap_printf(const char *format, ...)
{
    (void)format;
    return 0;
}

/* The SDK's flash_write/flush API returns void. Keep NOR failures visible
 * to the update state machine and verify each program before committing. */
static xpi_nor_config_t nor;
static bool nor_ready;

void __wrap_uf2_board_flash_init(void)
{
    xpi_nor_config_option_t options = {0};
    options.header.U = BOARD_APP_XPI_NOR_CFG_OPT_HDR;
    options.option0.U = BOARD_APP_XPI_NOR_CFG_OPT_OPT0;
    options.option1.U = BOARD_APP_XPI_NOR_CFG_OPT_OPT1;
    nor_ready = rom_xpi_nor_auto_config(BOARD_APP_XPI_NOR_XPI_BASE, &nor, &options) == status_success;
}

void __wrap_uf2_board_flash_read(uint32_t offset, void *data, uint32_t length)
{
    memcpy(data, (const void *)(BOARD_FLASH_BASE_ADDRESS + offset), length);
}

bool akalink_erase_sector(uint32_t address)
{
    if (!nor_ready)
        return false;
    const uint32_t irq = disable_global_irq(CSR_MSTATUS_MIE_MASK);
    const hpm_stat_t status = rom_xpi_nor_erase(BOARD_APP_XPI_NOR_XPI_BASE, xpi_xfer_channel_auto,
        &nor, address - BOARD_FLASH_BASE_ADDRESS, AKALINK_SECTOR_SIZE);
    restore_global_irq(irq & CSR_MSTATUS_MIE_MASK);
    l1c_dc_invalidate(address, AKALINK_SECTOR_SIZE);
    return status == status_success && *(volatile uint32_t *)address == UINT32_MAX;
}

bool akalink_program(uint32_t address, const void *data, uint32_t length)
{
    /* ROM requires word-aligned input in RAM, including the final signature. */
    uint32_t page[AKALINK_PAGE_SIZE / sizeof(uint32_t)];
    memcpy(page, data, length);
    const uint32_t irq = disable_global_irq(CSR_MSTATUS_MIE_MASK);
    const hpm_stat_t status = rom_xpi_nor_program(BOARD_APP_XPI_NOR_XPI_BASE, xpi_xfer_channel_auto,
        &nor, page, address - BOARD_FLASH_BASE_ADDRESS, length);
    restore_global_irq(irq & CSR_MSTATUS_MIE_MASK);
    l1c_dc_invalidate(address & ~(AKALINK_PAGE_SIZE - 1U), AKALINK_PAGE_SIZE);
    return status == status_success && memcmp((const void *)address, page, length) == 0;
}
