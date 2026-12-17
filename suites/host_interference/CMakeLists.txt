# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
get_filename_component(ZVISOR_BENCH_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES "${ZVISOR_BENCH_ROOT}")
if(ZVISOR_BENCH_GUEST_CPU0)
  if(BOARD MATCHES "^rock_5b_plus")
    list(APPEND DTC_OVERLAY_FILE "${CMAKE_CURRENT_LIST_DIR}/rock5b_cpu0_guest.overlay")
  else()
    list(APPEND DTC_OVERLAY_FILE "${CMAKE_CURRENT_LIST_DIR}/qemu_cpu0_guest.overlay")
  endif()
endif()
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(zvisor_bench_host_interference)

include(${ZEPHYR_BASE}/cmake/modules/zvisor.cmake)
zvisor_bind_sysbuild_guests(TARGET app)

target_sources(app PRIVATE src/main.c)
