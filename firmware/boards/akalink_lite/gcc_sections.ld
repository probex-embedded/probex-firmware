        /* GNU newlib-nano and GCC's out-of-line helpers on RV32. */
        *lib_a-memcpy*.o(.text .text.*)
        *lib_a-memset*.o(.text .text.*)
        *(.text.arm_paced_reset .text.close_swd_batch* .text.dap_word)
        *(.text.ewdg_unlock_refresh .text.fast_geometry .text.fgpio_slice_clocks*)
        *(.text.finish_trigger_selection .text.link_reset_pending .text.mem_ap_burst_words)
        *(.text.memory_fault .text.probex_pin_current_owner .text.probex_swd_stop)
        *(.text.qualify_program_buffer_streams .text.response_ok .text.start_timer .text.swd_fault)
        *(.text.word .text.arm_paced_abort .text.capture_pc)
