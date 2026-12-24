/*
 * The finished vDSO as a part of the kernel
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

#include <linux/const.h>
#include <asm/page.h>

	.section .data..page_aligned, "aw"
	.globl	vdso_start, vdso_end
	.balign	PAGE_SIZE
vdso_start:
	.incbin	"arch/arm/vdso/vdso.so"
	.balign	PAGE_SIZE
vdso_end:

	.previous
