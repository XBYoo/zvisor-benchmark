# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
get_filename_component(ZVISOR_BENCH_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
list(FIND ZEPHYR_EXTRA_MODULES "${ZVISOR_BENCH_ROOT}" _zb_idx)
if(_zb_idx EQUAL -1)
  list(APPEND ZEPHYR_EXTRA_MODULES "${ZVISOR_BENCH_ROOT}")
endif()
if(NOT EXISTS "$ENV{ZEPHYR_BASE}/dts/bindings/virtualization/qemu,ivshmem-flat.yaml")
  list(APPEND DTS_ROOT "${ZVISOR_BENCH_ROOT}/dts_compat")
endif()
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(zvisor_bench_ivshmem_ipc)

include(${ZEPHYR_BASE}/cmake/modules/zvisor.cmake)
zvisor_bind_sysbuild_guests(TARGET app)

target_sources(app PRIVATE src/main.c)
