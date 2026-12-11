# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
get_filename_component(ZVISOR_BENCH_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
list(FIND ZEPHYR_EXTRA_MODULES "${ZVISOR_BENCH_ROOT}" _zvisor_bench_idx)
if(_zvisor_bench_idx EQUAL -1)
  list(APPEND ZEPHYR_EXTRA_MODULES "${ZVISOR_BENCH_ROOT}")
endif()
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(coremark_guest)

if(NOT COREMARK_SOURCE_DIR)
  if(DEFINED ENV{COREMARK_SOURCE_DIR} AND NOT "$ENV{COREMARK_SOURCE_DIR}" STREQUAL "")
    set(COREMARK_SOURCE_DIR "$ENV{COREMARK_SOURCE_DIR}")
  elseif(NOT "${CONFIG_ZVISOR_COREMARK_SOURCE_DIR}" STREQUAL "")
    set(COREMARK_SOURCE_DIR "${CONFIG_ZVISOR_COREMARK_SOURCE_DIR}")
  else()
    foreach(_cm_cand
      "${ZVISOR_BENCH_ROOT}/../coremark"
      "${ZEPHYR_BASE}/../modules/benchmark/coremark"
      "${ZEPHYR_BASE}/../coremark"
    )
      if(EXISTS "${_cm_cand}/core_main.c")
        get_filename_component(COREMARK_SOURCE_DIR "${_cm_cand}" ABSOLUTE)
        break()
      endif()
    endforeach()
  endif()
endif()

if(NOT COREMARK_SOURCE_DIR OR NOT EXISTS "${COREMARK_SOURCE_DIR}/core_main.c")
  message(FATAL_ERROR
    "COREMARK_SOURCE_DIR ('${COREMARK_SOURCE_DIR}') does not contain unmodified "
    "EEMBC CoreMark sources (core_main.c). Pass -DCOREMARK_SOURCE_DIR=/path/to/coremark "
    "or export COREMARK_SOURCE_DIR."
  )
endif()

if(DEFINED COREMARK_ITERATIONS AND NOT "${COREMARK_ITERATIONS}" STREQUAL "")
  set(COREMARK_ITER_VALUE "${COREMARK_ITERATIONS}")
elseif(DEFINED ENV{COREMARK_ITERATIONS} AND NOT "$ENV{COREMARK_ITERATIONS}" STREQUAL "")
  set(COREMARK_ITER_VALUE "$ENV{COREMARK_ITERATIONS}")
else()
  set(COREMARK_ITER_VALUE "${CONFIG_ZVISOR_COREMARK_ITERATIONS}")
endif()

set(COREMARK_SRCS
  "${COREMARK_SOURCE_DIR}/core_list_join.c"
  "${COREMARK_SOURCE_DIR}/core_main.c"
  "${COREMARK_SOURCE_DIR}/core_matrix.c"
  "${COREMARK_SOURCE_DIR}/core_state.c"
  "${COREMARK_SOURCE_DIR}/core_util.c"
)

set_source_files_properties(${COREMARK_SRCS} PROPERTIES COMPILE_OPTIONS
  "-Wno-strict-prototypes;-Wno-old-style-definition;-Wno-unused-parameter;-Wno-sign-compare"
)

target_include_directories(app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/port"
  "${COREMARK_SOURCE_DIR}"
)

target_compile_definitions(app PRIVATE
  ITERATIONS=${COREMARK_ITER_VALUE}
  PERFORMANCE_RUN=1
  TOTAL_DATA_SIZE=2000
  FLAGS_STR="-O2"
)

target_sources(app PRIVATE
  port/core_portme.c
  ${COREMARK_SRCS}
)
