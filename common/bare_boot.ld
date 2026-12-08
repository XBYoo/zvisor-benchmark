/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

ENTRY(_start)

SECTIONS
{
	. = 0x40000000;
	.text : {
		*(.text*)
	}
}
