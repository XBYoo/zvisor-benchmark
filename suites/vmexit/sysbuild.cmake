# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

include(${ZEPHYR_BASE}/cmake/modules/zvisor_sysbuild.cmake)

zvisor_sysbuild_watch_dts(
  INPUTS
    "${APP_DIR}/boards/qemu_cortex_a53.overlay"
    "${APP_DIR}/boards/qemu_cortex_a53_qemu_cortex_a53_smp_el2.overlay"
    "${APP_DIR}/boards/rock_5b_rk3588_smp.overlay"
    "${APP_DIR}/../../common/qemu_vm0_2m.dtsi"
    "${APP_DIR}/../../common/boards/rock_5b/rock_5b_vm0_16m.dtsi"
)

set(_guest_overlays
  "${APP_DIR}/../../common/guest_bench_shm.overlay"
  "${APP_DIR}/../../common/guest_16m_ivshmem.overlay"
)
if(BOARD MATCHES "^rock_5b")
  list(APPEND _guest_overlays "${APP_DIR}/../../common/guest_rock5b_clock.overlay")
else()
  list(APPEND _guest_overlays "${APP_DIR}/../../common/guest_pl031.overlay")
endif()

zvisor_sysbuild_add_guest(
  APPLICATION vmexit_guest
  SOURCE_DIR ${APP_DIR}/payload
  BOARD zvisor_vm
  VM_IDS 0
  CONF_FILES
    ${APP_DIR}/payload/guest_only.conf
    ${APP_DIR}/../../common/guest_shm.conf
  OVERLAY_FILES
    ${_guest_overlays}
)
