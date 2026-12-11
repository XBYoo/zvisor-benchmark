# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
get_filename_component(ZVISOR_BENCH_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
list(FIND ZEPHYR_EXTRA_MODULES "${ZVISOR_BENCH_ROOT}" _zvisor_bench_idx)
if(_zvisor_bench_idx EQUAL -1)
  list(APPEND ZEPHYR_EXTRA_MODULES "${ZVISOR_BENCH_ROOT}")
endif()
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(coremark_pro_guest)

if(NOT COREMARK_PRO_SOURCE_DIR)
  if(DEFINED ENV{COREMARK_PRO_SOURCE_DIR} AND NOT "$ENV{COREMARK_PRO_SOURCE_DIR}" STREQUAL "")
    set(COREMARK_PRO_SOURCE_DIR "$ENV{COREMARK_PRO_SOURCE_DIR}")
  elseif(NOT "${CONFIG_ZVISOR_COREMARK_PRO_SOURCE_DIR}" STREQUAL "")
    set(COREMARK_PRO_SOURCE_DIR "${CONFIG_ZVISOR_COREMARK_PRO_SOURCE_DIR}")
  else()
    foreach(_cmpro_cand
      "${ZVISOR_BENCH_ROOT}/../coremark-pro"
      "${ZEPHYR_BASE}/../modules/benchmark/coremark-pro"
      "${ZEPHYR_BASE}/../coremark-pro"
    )
      if(EXISTS "${_cmpro_cand}/mith/src/mith_lib.c")
        get_filename_component(COREMARK_PRO_SOURCE_DIR "${_cmpro_cand}" ABSOLUTE)
        break()
      endif()
    endforeach()
  endif()
endif()

if(NOT COREMARK_PRO_SOURCE_DIR OR NOT EXISTS "${COREMARK_PRO_SOURCE_DIR}/mith/src/mith_lib.c")
  message(FATAL_ERROR
    "COREMARK_PRO_SOURCE_DIR ('${COREMARK_PRO_SOURCE_DIR}') does not contain unmodified "
    "EEMBC CoreMark-PRO sources. Pass -DCOREMARK_PRO_SOURCE_DIR=/path/to/coremark-pro "
    "or export COREMARK_PRO_SOURCE_DIR."
  )
endif()

set(MITH_DIR "${COREMARK_PRO_SOURCE_DIR}/mith")
set(FP_DIR "${COREMARK_PRO_SOURCE_DIR}/benchmarks/fp")
set(WLD_DIR "${COREMARK_PRO_SOURCE_DIR}/workloads")

set(MITH_SRCS
  "${MITH_DIR}/src/md5.c"
  "${MITH_DIR}/src/mith_lib.c"
  "${MITH_DIR}/src/mith_workload.c"
  "${MITH_DIR}/src/th_bignum.c"
  "${MITH_DIR}/src/th_encode.c"
  "${MITH_DIR}/src/th_getopt.c"
  "${MITH_DIR}/src/th_lib.c"
  "${MITH_DIR}/src/th_math.c"
  "${MITH_DIR}/src/th_rand.c"
  "${MITH_DIR}/al/src/al_file.c"
  "${MITH_DIR}/al/src/al_single.c"
  "${MITH_DIR}/al/src/th_al.c"
)

set(WORKLOAD_SRCS "")
set(WORKLOAD_INC "")
set(WORKLOAD_DEFS "")
set(WORKLOAD_MAIN_FILE "")
set(FP_PRECISION_BITS 32)

if(CONFIG_ZVISOR_CMPRO_LINEAR_ALG)
  set(WORKLOAD_MAIN_FILE
    "${WLD_DIR}/linear_alg-mid-100x100-sp/linear_alg-mid-100x100-sp.c"
  )
  set(WORKLOAD_SRCS
    "${FP_DIR}/linpack/linpack.c"
    "${FP_DIR}/linpack/ref/inputs_f32.c"
  )
  set(WORKLOAD_INC "${FP_DIR}/linpack")
  set(WORKLOAD_DEFS USE_FP32=1 SP=1)
  set(FP_PRECISION_BITS 32)
elseif(CONFIG_ZVISOR_CMPRO_LOOPS)
  set(WORKLOAD_MAIN_FILE
    "${WLD_DIR}/loops-all-mid-10k-sp/loops-all-mid-10k-sp.c"
  )
  set(WORKLOAD_SRCS
    "${FP_DIR}/loops/loops.c"
    "${FP_DIR}/loops/ref-sp/1k.c"
    "${FP_DIR}/loops/ref-sp/10k.c"
    "${FP_DIR}/loops/ref-sp/100k.c"
    "${FP_DIR}/loops/ref-sp/1kdot.c"
    "${FP_DIR}/loops/ref-sp/10kdot.c"
    "${FP_DIR}/loops/ref-sp/100kdot.c"
    "${FP_DIR}/loops/ref-sp/100.c"
    "${FP_DIR}/loops/ref-sp/32.c"
  )
  set(WORKLOAD_INC "${FP_DIR}/loops")
  set(WORKLOAD_DEFS USE_FP32=1 SP=1)
  set(FP_PRECISION_BITS 32)
elseif(CONFIG_ZVISOR_CMPRO_NNET)
  set(WORKLOAD_MAIN_FILE
    "${WLD_DIR}/nnet_test/nnet_test.c"
  )
  set(WORKLOAD_SRCS
    "${FP_DIR}/nnet/nnet.c"
    "${FP_DIR}/nnet/ref/letters.c"
    "${FP_DIR}/nnet/ref/1letter.c"
  )
  set(WORKLOAD_INC "${FP_DIR}/nnet")
  set(WORKLOAD_DEFS USE_FP64=1 DP=1)
  set(FP_PRECISION_BITS 64)
elseif(CONFIG_ZVISOR_CMPRO_RADIX2)
  set(WORKLOAD_MAIN_FILE
    "${WLD_DIR}/radix2-big-64k/radix2-big-64k.c"
  )
  set(WORKLOAD_SRCS
    "${FP_DIR}/fft_radix2/fft_radix2.c"
    "${FP_DIR}/fft_radix2/ref/data3_big.c"
    "${FP_DIR}/preset/fake_3.c"
  )
  set(WORKLOAD_INC "${FP_DIR}/fft_radix2")
  set(WORKLOAD_DEFS USE_FP64=1 DP=1 SELECT_PRESET=1)
  set(FP_PRECISION_BITS 64)
endif()

set(UPSTREAM_ALL_SRCS ${MITH_SRCS} ${WORKLOAD_SRCS} "${WORKLOAD_MAIN_FILE}")
set_source_files_properties(${UPSTREAM_ALL_SRCS} PROPERTIES COMPILE_OPTIONS
  "-Wno-strict-prototypes;-Wno-old-style-definition;-Wno-unused-parameter;-Wno-sign-compare;-Wno-unused-variable;-Wno-unused-but-set-variable;-Wno-implicit-fallthrough;-Wno-missing-braces;-Wno-format-security;-Wno-format;-Wno-maybe-uninitialized;-Wno-parentheses;-Wno-pointer-sign;-Wno-char-subscripts;-Wno-misleading-indentation;-Wno-incompatible-pointer-types;-Wno-double-promotion"
)

set_source_files_properties("${MITH_DIR}/al/src/th_al.c" PROPERTIES
  COMPILE_DEFINITIONS
    "al_signal_start=zvisor_unused_al_signal_start;al_signal_finished=zvisor_unused_al_signal_finished;al_signal_now=zvisor_unused_al_signal_now;al_ticks_per_sec=zvisor_unused_al_ticks_per_sec;al_tick_granularity=zvisor_unused_al_tick_granularity;al_exit=zvisor_unused_al_exit;al_getenv=zvisor_unused_al_getenv"
)

set_source_files_properties("${MITH_DIR}/src/th_getopt.c" PROPERTIES
  COMPILE_DEFINITIONS "opterr=cmpro_opterr;optopt=cmpro_optopt"
)

set_source_files_properties("${WORKLOAD_MAIN_FILE}" PROPERTIES
  COMPILE_DEFINITIONS "main=coremark_pro_workload_main"
)

target_include_directories(app PRIVATE
  "${MITH_DIR}/include"
  "${MITH_DIR}/al/include"
  "${WORKLOAD_INC}"
)

target_compile_definitions(app PRIVATE
  _POSIX_C_SOURCE=200809L
  EE_SIZEOF_LONG=8
  EE_SIZEOF_INT=4
  EE_SIZEOF_PTR=8
  BMDEBUG=0
  THDEBUG=0
  HOST_EXAMPLE_CODE=1
  USE_CLOCK=1
  USE_SINGLE_CONTEXT=1
  HAVE_PTHREAD=0
  FAKE_FILEIO=1
  HAVE_SYS_STAT_H=0
  STUB_STAT=1
  NO_ALIGNED_ALLOC=1
  HAVE_UNISTD_H=0
  FP_KERNELS_SUPPORT=1
  ZVISOR_CMPRO_FP_BITS=${FP_PRECISION_BITS}
  ${WORKLOAD_DEFS}
)

target_sources(app PRIVATE
  port/th_al_zephyr.c
  ${UPSTREAM_ALL_SRCS}
)

target_link_libraries(app PRIVATE m)
