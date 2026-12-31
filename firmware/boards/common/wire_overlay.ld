    /* SPDX-License-Identifier: BSD-3-Clause */
    /* Frequency-independent functions share a second, fixed execution
     * address. Rate changes must never invalidate the calling wire code. */
    __wire_start = ALIGN(__scan_ilm_end, 32);
    __wire_load = __scan_flash_end;
    OVERLAY __wire_start : NOCROSSREFS AT(__wire_load) {
        .wire_arm_swd   { *(.wire.arm_swd) . = ALIGN(8); }
        .wire_arm_jtag  { *(.wire.arm_jtag) . = ALIGN(8); }
        .wire_cjtag     { *(.wire.cjtag) . = ALIGN(8); }
        .wire_wch_sdi   { *(.wire.wch_sdi) . = ALIGN(8); }
        .wire_wch_rvswd { *(.wire.wch_rvswd) . = ALIGN(8); }
    } > ILM
    __scan_ilm_end = __wire_start + MAX(MAX(SIZEOF(.wire_arm_swd), SIZEOF(.wire_arm_jtag)),
        MAX(SIZEOF(.wire_cjtag), MAX(SIZEOF(.wire_wch_sdi), SIZEOF(.wire_wch_rvswd))));
    __scan_flash_end = __wire_load + SIZEOF(.wire_arm_swd) + SIZEOF(.wire_arm_jtag)
        + SIZEOF(.wire_cjtag) + SIZEOF(.wire_wch_sdi) + SIZEOF(.wire_wch_rvswd);
