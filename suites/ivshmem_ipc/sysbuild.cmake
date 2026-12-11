# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

include(${ZEPHYR_BASE}/cmake/modules/zvisor_sysbuild.cmake)

zvisor_sysbuild_watch_dts(
  INPUTS
    "${APP_DIR}/boards/qemu_cortex_a53.overlay"
)

zvisor_sysbuild_add_guest(
  APPLICATION ipc_initiator
  SOURCE_DIR ${APP_DIR}/initiator
  BOARD zvisor_vm
  VM_IDS 0
  CONF_FILES
    ${APP_DIR}/../../common/guest_shm.conf
)

zvisor_sysbuild_add_guest(
  APPLICATION ipc_responder
  SOURCE_DIR ${APP_DIR}/responder
  BOARD zvisor_vm
  VM_IDS 1
)
