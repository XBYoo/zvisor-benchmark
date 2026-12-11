# SPDX-License-Identifier: Apache-2.0
# Provide external Zephyr module glue (MODULE_EXT_ROOT) for unmodified
# upstream eembc/coremark, whose zephyr/module.yml sets cmake-ext & kconfig-ext.

set(ZEPHYR_COREMARK_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}/coremark")
set(ZEPHYR_COREMARK_KCONFIG "${CMAKE_CURRENT_LIST_DIR}/coremark/Kconfig")
