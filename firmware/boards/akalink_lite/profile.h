// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "board_hal.h"

typedef enum { AKALINK_UNKNOWN = 0, AKALINK_LITE = 6, AKALINK_PRO = 7 } akalink_model_t;

static inline akalink_model_t akalink_detect(bool pb08, bool pb09)
{
    if (!pb08)
        return AKALINK_UNKNOWN;
    return pb09 ? AKALINK_LITE : AKALINK_PRO;
}

/* Called once before USB registration, after rejecting unknown straps. */
static inline void akalink_apply_model(akalink_model_t model, probex_board_info_t *info)
{
    const bool pro = model == AKALINK_PRO;
    info->usb_product = pro ? "ProbeX Pro" : "ProbeX Lite";
    info->usb_serial_prefix = pro ? "PXPRO-" : "PXLITE-";
    info->profile_id = model;
    info->log_uart_supported = pro;
    info->jtag_trst_supported = pro;
}
