# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

include(${ZEPHYR_BASE}/cmake/modules/zvisor_sysbuild.cmake)

zvisor_sysbuild_watch_dts(
  INPUTS
    "${APP_DIR}/boards/qemu_cortex_a53.overlay"
    "${APP_DIR}/../../common/qemu_vm0_16m.dtsi"
)

if(DEFINED COREMARK_PRO_SOURCE_DIR)
  set(coremark_pro_guest_COREMARK_PRO_SOURCE_DIR
    "${COREMARK_PRO_SOURCE_DIR}" CACHE PATH "CoreMark-PRO source dir" FORCE
  )
endif()

zvisor_sysbuild_add_guest(
  APPLICATION coremark_pro_guest
  SOURCE_DIR ${APP_DIR}/payload
  BOARD zvisor_vm
  VM_IDS 0
  CONF_FILES
    ${APP_DIR}/../../common/guest_shm.conf
)
