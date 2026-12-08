# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
get_filename_component(ZVISOR_BENCH_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES "${ZVISOR_BENCH_ROOT}")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(thread_metric_guest)

set(TM_SRC "${ZEPHYR_BASE}/tests/benchmarks/thread_metric/src")
target_include_directories(app PRIVATE "${TM_SRC}")

target_compile_definitions(app PRIVATE
  TM_TEST_DURATION=${CONFIG_ZVISOR_TM_DURATION_SEC}
)

set_source_files_properties("${TM_SRC}/tm_porting_layer_zephyr.c" PROPERTIES
  COMPILE_DEFINITIONS
    "tm_initialize=zvisor_upstream_tm_initialize;tm_thread_sleep=zvisor_upstream_tm_thread_sleep"
)

target_sources(app PRIVATE
  "${TM_SRC}/tm_porting_layer_zephyr.c"
  src/tm_zvisor_port.c
)

target_sources_ifdef(CONFIG_ZVISOR_TM_BASIC app PRIVATE "${TM_SRC}/tm_basic_processing_test.c")
target_sources_ifdef(CONFIG_ZVISOR_TM_COOPERATIVE app PRIVATE "${TM_SRC}/tm_cooperative_scheduling_test.c")
target_sources_ifdef(CONFIG_ZVISOR_TM_INTERRUPT app PRIVATE "${TM_SRC}/tm_interrupt_processing_test.c")
target_sources_ifdef(CONFIG_ZVISOR_TM_INTERRUPT_PREEMPTION app PRIVATE "${TM_SRC}/tm_interrupt_preemption_processing_test.c")
target_sources_ifdef(CONFIG_ZVISOR_TM_MEMORY_ALLOCATION app PRIVATE "${TM_SRC}/tm_memory_allocation_test.c")
target_sources_ifdef(CONFIG_ZVISOR_TM_MESSAGE app PRIVATE "${TM_SRC}/tm_message_processing_test.c")
target_sources_ifdef(CONFIG_ZVISOR_TM_PREEMPTIVE app PRIVATE "${TM_SRC}/tm_preemptive_scheduling_test.c")
target_sources_ifdef(CONFIG_ZVISOR_TM_SYNCHRONIZATION app PRIVATE "${TM_SRC}/tm_synchronization_processing_test.c")
