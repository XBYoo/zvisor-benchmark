# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

if(CONFIG_ZVISOR_BENCH_PAYLOAD OR CONFIG_ZVISOR_BENCH_GUEST_SHM_CONSOLE OR CONFIG_ZVISOR_BENCH_HOST OR CONFIG_ZVISOR_BENCH_RAMLOG)
  zephyr_include_directories(include)
  zephyr_library_named(zvisor_benchmark)

  zephyr_library_sources_ifdef(CONFIG_ZVISOR_BENCH_PAYLOAD lib/bench_payload.c)
  zephyr_library_sources_ifdef(CONFIG_ZVISOR_BENCH_GUEST_SHM_CONSOLE lib/bench_guest_shm.c)
  zephyr_library_sources_ifdef(CONFIG_ZVISOR_BENCH_HOST lib/bench_host.c)
  zephyr_library_sources_ifdef(CONFIG_ZVISOR_BENCH_RAMLOG lib/bench_ramlog.c)
endif()
