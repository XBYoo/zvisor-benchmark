# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

include(${ZEPHYR_BASE}/cmake/modules/zvisor_sysbuild.cmake)

zvisor_sysbuild_watch_dts(
  INPUTS
    "${APP_DIR}/boards/qemu_cortex_a53.overlay"
    "${APP_DIR}/boards/qemu_cortex_a53_qemu_cortex_a53_smp_el2.overlay"
    "${APP_DIR}/boards/rock_5b_rk3588_smp.overlay"
    "${APP_DIR}/boards/rock_5b_plus_rk3588_smp.overlay"
)

set(_guest0_overlays)
set(_guest1_overlays)
if(BOARD MATCHES "^rock_5b_plus")
  set(_guest0_overlays OVERLAY_FILES
    "${APP_DIR}/common/guest_ivshmem.overlay"
    "${APP_DIR}/../../common/guest_rock5b_clock.overlay"
  )
  set(_guest1_overlays OVERLAY_FILES
    "${APP_DIR}/common/guest_ivshmem_vm1.overlay"
    "${APP_DIR}/../../common/guest_rock5b_clock.overlay"
  )
elseif(BOARD_QUALIFIERS MATCHES "smp_el2")
  set(_guest0_overlays OVERLAY_FILES "${APP_DIR}/common/guest_ivshmem.overlay")
  set(_guest1_overlays OVERLAY_FILES "${APP_DIR}/common/guest_ivshmem_vm1.overlay")
endif()

zvisor_sysbuild_add_guest(
  APPLICATION ipc_initiator
  SOURCE_DIR ${APP_DIR}/initiator
  BOARD zvisor_vm
  VM_IDS 0
  CONF_FILES
    ${APP_DIR}/../../common/guest_shm.conf
  ${_guest0_overlays}
)

zvisor_sysbuild_add_guest(
  APPLICATION ipc_responder
  SOURCE_DIR ${APP_DIR}/responder
  BOARD zvisor_vm
  VM_IDS 1
  ${_guest1_overlays}
)
