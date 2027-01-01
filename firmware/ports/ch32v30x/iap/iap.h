/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "layout.h"
enum state { IAP_INVALID, IAP_READY, IAP_REQUEST, IAP_UPDATING };
enum result { IAP_ACK, IAP_ERROR, IAP_REBOOT };
enum state boot_state(void);
bool record(enum state state, uint32_t length);
bool request_iap(void);
bool program_page(uint32_t offset, const uint32_t *data);
bool matches(uint32_t offset, const uint8_t *bytes, uint32_t count);
bool valid_application(uint32_t length);
void cancel_transfer(void);
enum result receive_frame(const uint8_t *frame, uint32_t len);
bool restore_application(void);
