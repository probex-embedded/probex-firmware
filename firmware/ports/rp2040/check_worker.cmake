# SPDX-License-Identifier: BSD-3-Clause
# Check the linked image, including builds without the Arm worker.
execute_process(COMMAND "${NM}" -n "${ELF}" OUTPUT_VARIABLE symbols COMMAND_ERROR_IS_FATAL ANY)
set(sram_required)
if(ARM_WORKER)
    list(APPEND sram_required pico1_sample_words arm_stream_run worker worker_vectors worker_stack reset_irq worker_fault
        probex_swd_exchange)
endif()
foreach(name IN LISTS sram_required)
    if(NOT symbols MATCHES "200[0-3][0-9a-f][0-9a-f][0-9a-f][0-9a-f] [a-zA-Z] ${name}\n")
        message(FATAL_ERROR "Pico 1 hot symbol missing or outside SRAM: ${name}")
    endif()
endforeach()
