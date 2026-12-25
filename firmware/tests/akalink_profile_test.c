// SPDX-License-Identifier: BSD-3-Clause
#include <assert.h>
#include <string.h>
#include "akalink_lite/profile.h"
#include "probex_usb_descriptors.h"

static probex_board_info_t board;
const probex_board_info_t *probex_board_info(void) { return &board; }
size_t probex_pal_read_uid_words(uint32_t *words, size_t n)
{
    assert(n >= 2);
    words[0] = 0x01234567U;
    words[1] = 0x89abcdefU;
    return 2;
}
void *probex_memcpy(void *dst, const void *src, size_t n) { return memcpy(dst, src, n); }

static void check(bool pb09, unsigned id, bool log)
{
    akalink_apply_model(akalink_detect(true, pb09), &board);
    probex_usb_init_identity();
    assert(board.profile_id == id && board.log_uart_supported == log);
    assert(board.jtag_trst_supported == log);
    const struct usb_descriptor *usb = &probex_usb_descriptor;
    assert((usb->string_descriptor_callback(USB_SPEED_HIGH, 6) != NULL) == log);
    for (int high = 0; high <= 1; ++high) {
        uint8_t speed = high ? USB_SPEED_HIGH : USB_SPEED_FULL;
        assert(strcmp(usb->string_descriptor_callback(speed, 2), log ? "ProbeX Pro" : "ProbeX Lite") == 0);
        assert(usb->device_descriptor_callback(speed)[16] == 3);
        assert(strcmp(usb->string_descriptor_callback(speed, 3),
                      log ? "PXPRO-28C7D1AE" : "PXLITE-28C7D1AE") == 0);
        const uint8_t *config = usb->config_descriptor_callback(speed);
        const uint8_t *other = usb->other_speed_descriptor_callback(speed);
        assert(config[4] == (log ? 5 : 3) && other[4] == config[4]);
        assert(config[1] == 2 && other[1] == 7);
        assert(config[22] == (high ? 0 : 64) && other[22] == (high ? 64 : 0));
        assert(config[23] == (high ? 2 : 0) && other[23] == (high ? 0 : 2));
    }
}

int main(void)
{
    assert(akalink_detect(false, false) == AKALINK_UNKNOWN);
    assert(akalink_detect(false, true) == AKALINK_UNKNOWN);
    check(true, 6, false);
    check(false, 7, true);
    check(true, 6, false);
}
