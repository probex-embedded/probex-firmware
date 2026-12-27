/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef unsigned clock_name_t;
typedef unsigned clk_src_t;
typedef int hpm_stat_t;
#define GET_CLOCK_SOURCE_FROM_CLK_SRC(x) (x)
enum { status_success = 0, status_uart_no_suitable_baudrate_parameter_found = 1 };
uint32_t get_frequency_for_source(clk_src_t);
clk_src_t clock_get_source(clock_name_t);
uint32_t clock_get_divider(clock_name_t);
hpm_stat_t clock_set_source_divider(clock_name_t, clk_src_t, uint32_t);
hpm_stat_t clock_wait_source_stable(clock_name_t);
