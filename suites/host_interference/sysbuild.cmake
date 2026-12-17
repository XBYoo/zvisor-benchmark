# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

include(${ZEPHYR_BASE}/cmake/modules/zvisor_sysbuild.cmake)

zvisor_sysbuild_watch_dts(
  INPUTS
    "${APP_DIR}/boards/qemu_cortex_a53_qemu_cortex_a53_smp_el2.overlay"
    "${APP_DIR}/boards/rock_5b_plus_rk3588_smp.overlay"
    "${APP_DIR}/rock5b_cpu0_guest.overlay"
    "${APP_DIR}/qemu_cpu0_guest.overlay"
)

set(_guest_overlays)
if(BOARD MATCHES "^rock_5b_plus")
  set(_guest_overlays OVERLAY_FILES
    "${APP_DIR}/../../common/guest_bench_shm.overlay"
    "${APP_DIR}/../../common/guest_rock5b_clock.overlay"
  )
else()
  set(_guest_overlays OVERLAY_FILES "${APP_DIR}/../../common/guest_bench_shm.overlay")
endif()

zvisor_sysbuild_add_guest(
  APPLICATION intrf_guest
  SOURCE_DIR ${APP_DIR}/guest
  BOARD zvisor_vm
  VM_IDS 0
  CONF_FILES
    ${APP_DIR}/../../common/guest_shm.conf
  ${_guest_overlays}
)
