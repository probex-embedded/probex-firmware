// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include "board_api.h"

#undef UF2_PRODUCT_NAME
#undef USB_PRODUCT
#define USB_PRODUCT UF2_PRODUCT_NAME
#undef UF2_BOARD_ID
#define UF2_PRODUCT_NAME "ProbeX akaLink UF2"
#define UF2_BOARD_ID "akalink"
#undef UF2_AVAILABLE_BOARD_FLASH_SIZE
#define UF2_AVAILABLE_BOARD_FLASH_SIZE UF2_AKALINK_CAPACITY
