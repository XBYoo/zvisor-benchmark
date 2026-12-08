# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
get_filename_component(ZVISOR_BENCH_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES "${ZVISOR_BENCH_ROOT}")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(zvisor_bench_host_regression)

set(LATENCY_SRC "${ZEPHYR_BASE}/tests/benchmarks/kernel_latency/src")
target_include_directories(app PRIVATE "${LATENCY_SRC}")

target_sources(app PRIVATE
  src/metadata.c
  "${LATENCY_SRC}/thread.c"
  "${LATENCY_SRC}/semaphore.c"
  "${LATENCY_SRC}/mutex.c"
  "${LATENCY_SRC}/fifo.c"
  "${LATENCY_SRC}/lifo.c"
  "${LATENCY_SRC}/stack.c"
  "${LATENCY_SRC}/heap.c"
  "${LATENCY_SRC}/condvar.c"
  "${LATENCY_SRC}/yield_queue.c"
)
target_sources_ifdef(CONFIG_EVENTS app PRIVATE "${LATENCY_SRC}/events.c")
