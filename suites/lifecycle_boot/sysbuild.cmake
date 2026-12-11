# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

include(${ZEPHYR_BASE}/cmake/modules/zvisor_sysbuild.cmake)

zvisor_sysbuild_watch_dts(
  INPUTS
    "${APP_DIR}/boards/qemu_cortex_a53.overlay"
    "${APP_DIR}/boards/qemu_cortex_a53_qemu_cortex_a53_smp_el2.overlay"
    "${APP_DIR}/boards/rock_5b_rk3588_smp.overlay"
    "${APP_DIR}/boards/rock_5b_plus_rk3588_smp.overlay"
    "${APP_DIR}/../../common/qemu_vm0_2m.dtsi"
)

set(_guest_overlays)
if(BOARD MATCHES "^rock_5b_plus")
  set(_guest_overlays OVERLAY_FILES
    "${APP_DIR}/../../common/guest_bench_shm.overlay"
    "${APP_DIR}/../../common/guest_rock5b_clock.overlay"
  )
elseif(BOARD_QUALIFIERS MATCHES "smp_el2")
  set(_guest_overlays OVERLAY_FILES "${APP_DIR}/../../common/guest_bench_shm.overlay")
endif()

zvisor_sysbuild_add_guest(
  APPLICATION boot_guest
  SOURCE_DIR ${APP_DIR}/payload
  BOARD zvisor_vm
  VM_IDS 0
  ${_guest_overlays}
)
