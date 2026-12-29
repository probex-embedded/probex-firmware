/* SPDX-License-Identifier: BSD-3-Clause */
#include <assert.h>
#include "tunnel_arm_native.c"
arm_swd_error_t g_arm_swd_error;

int main(void)
{
    assert(completed_step_needs_halt(0x00130007U));
    assert(completed_step_needs_halt(0x0013000fU));
    assert(completed_step_needs_halt(0x00030007U));
    assert(!completed_step_needs_halt(0x00130003U));
    assert(!completed_step_needs_halt(0x02130007U));
    assert(!completed_step_needs_halt(0x001b0007U));
    assert(!completed_step_needs_halt(0x00110005U));
    assert(tunnel_arm_native_actions() == 0x1dffeU);
    uint8_t body[28] = {ARM_NATIVE_APV2, ARM_NATIVE_STEP_REGS};
    tunnel_frame_t frame = {.body = body, .body_length = 24U};
    probex_store_le64(body + 16, UINT64_C(0x100009000));
    assert(valid_request(ARM_NATIVE_STEP_REGS, 0, 1, 0, &frame));
    assert(!valid_request(ARM_NATIVE_STEP_REGS, 0, 0, 0, &frame));
    assert(valid_request(ARM_NATIVE_READ_REGS, 0, 0, 0, &frame));
    assert(!valid_request(ARM_NATIVE_INSTALL, 0, 1, 0, &frame));
    frame.body_length = 28U;
    assert(valid_request(ARM_NATIVE_GROUP, 0, 1, 1, &frame));
    assert(!valid_request(ARM_NATIVE_GROUP, 0, 1, 2, &frame));
    assert(!valid_request(17, 0, 1, 1, &frame));
    body[24] = 1U;
    assert(!valid_request(ARM_NATIVE_GROUP, 0, 1, 1, &frame));
    body[24] = 0U;
    body[0] = ARM_NATIVE_GROUP;
    probex_store_le32(body + 16, 0x2000U);
    probex_store_le32(body + 20, 0x2002U);
    frame.body_length = 24U;
    assert(valid_request(ARM_NATIVE_GROUP, 0, UINT32_MAX - 1U, 2, &frame));
    assert(!valid_request(ARM_NATIVE_GROUP, 0, UINT32_MAX, 2, &frame));
    assert(!valid_request(ARM_NATIVE_GROUP, 1, 1, 2, &frame));
    assert(!valid_request(ARM_NATIVE_GROUP, 0, 0, 2, &frame));
    body[0] = ARM_NATIVE_APV2;
    probex_store_le64(body + 16, UINT64_C(0x100009000));
    frame.body_length = 28U;
    body[24] = ARM_POINT_ACCESS;
    body[26] = 32;
    assert(valid_request(ARM_NATIVE_INSTALL, 0, 1, 0x2000, &frame));
    assert(!valid_request(ARM_NATIVE_INSTALL, 0, 1, 0x2001, &frame));
    frame.body_length = 24U;
    assert(valid_request(ARM_NATIVE_REMOVE, 0, 2, 1, &frame));
    assert(valid_request(ARM_NATIVE_INVENTORY, 0, 0, 0, &frame));
    body[16] = 1;
    assert(!valid_request(ARM_NATIVE_STEP_REGS, 0, 1, 0, &frame));
    body[16] = 0;
    frame.body_length = 16;
    assert(!valid_request(ARM_NATIVE_STEP_REGS, 0, 1, 0, &frame));

    const uint8_t actions[] = {ARM_NATIVE_INSTALL, ARM_NATIVE_REMOVE};
    for (unsigned i = 0U; i < sizeof(actions); ++i) {
        assert(native_budget_ms(actions[i], 0U, 100000U, true) == 160U);
        assert(native_budget_ms(actions[i], 0U, 100000U, false) == 80U);
        assert(native_budget_ms(actions[i], 0U, 500000U, true) == 32U);
        assert(native_budget_ms(actions[i], 0U, 30000000U, true) == 20U);
    }
    assert(native_budget_ms(ARM_NATIVE_STEP, 0U, 100000U, true) == 20U);
    assert(native_budget_ms(ARM_NATIVE_WAIT, 7U, 100000U, true) == 7U);
    return 0;
}
