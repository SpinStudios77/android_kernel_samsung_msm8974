/*
 * Layout of the vDSO: a small shared library in a single page
 *
 * Follows the one of later ARM kernels (Copyright 2015 Mentor Graphics
 * Corporation, Nathan Lynch).
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

#include <linux/const.h>
#include <asm/page.h>

OUTPUT_FORMAT("elf32-littlearm", "elf32-bigarm", "elf32-littlearm")
OUTPUT_ARCH(arm)

SECTIONS
{
	. = SIZEOF_HEADERS;

	.hash		: { *(.hash) }			:text
	.dynsym		: { *(.dynsym) }
	.dynstr		: { *(.dynstr) }
	.gnu.version	: { *(.gnu.version) }
	.gnu.version_d	: { *(.gnu.version_d) }
	.gnu.version_r	: { *(.gnu.version_r) }
	.rodata		: { *(.rodata*) }
	.ARM.extab	: { *(.ARM.extab*) }
	.ARM.exidx	: { *(.ARM.exidx*) }		:text	:exidx
	.dynamic	: { *(.dynamic) }		:text	:dynamic
	.text		: { *(.text*) }			:text	=0xe7f001f2

	/* The linker makes these, they stay empty */
	.got		: { *(.got) }
	.rel.plt	: { *(.rel.plt) }
	.rel.dyn	: { *(.rel.dyn) }

	/DISCARD/	: {
		*(.note.*)
		*(.comment)
		*(.data .data.* .bss .bss.*)
	}

	ASSERT(. <= PAGE_SIZE, "the vDSO has to fit into one page")
}

PHDRS
{
	text		PT_LOAD		FLAGS(5) FILEHDR PHDRS;
	dynamic		PT_DYNAMIC	FLAGS(4);
	exidx		0x70000001	FLAGS(4);	/* PT_ARM_EXIDX */
}

VERSION
{
	LINUX_2.6 {
	global:
		__vdso_clock_gettime;
		__vdso_gettimeofday;
	local: *;
	};
}
