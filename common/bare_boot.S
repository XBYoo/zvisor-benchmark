/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef BENCH_TARGET_CPU
#define BENCH_TARGET_CPU 1
#endif

.section .text
.global _start
_start:
	mrs	x0, mpidr_el1
	and	x0, x0, #0xffffff
	cbnz	x0, 1f

	ldr	x0, =0xc4000003
	mov	x1, #BENCH_TARGET_CPU
	ldr	x2, =BENCH_ENTRY
	mov	x3, #0
	smc	#0
1:
	wfi
	b	1b
