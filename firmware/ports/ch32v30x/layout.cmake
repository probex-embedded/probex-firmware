# SPDX-License-Identifier: BSD-3-Clause
set(base 0x08000000)
math(EXPR app "${base}+8192")
math(EXPR meta "${base}+224*1024-4096")
set(limit ${meta})
configure_file("${CMAKE_CURRENT_LIST_DIR}/layout.h.in" "${CMAKE_CURRENT_BINARY_DIR}/generated/layout.h" @ONLY)
