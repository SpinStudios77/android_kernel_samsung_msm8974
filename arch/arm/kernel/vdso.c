/*
 * The time without a system call: the kernel's side of the vDSO
 *
 * Follows the one of later ARM kernels (Copyright 2015 Mentor Graphics
 * Corporation, Nathan Lynch).
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

#include <linux/cache.h>
#include <linux/clocksource.h>
#include <linux/elf.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/math64.h>
#include <linux/mm.h>
#include <linux/time.h>
#include <asm/arch_timer.h>
#include <asm/barrier.h>
#include <asm/cacheflush.h>
#include <asm/page.h>
#include <asm/vdso.h>
#include <asm/vdso_datapage.h>

extern char vdso_start, vdso_end;

static union vdso_data_store vdso_store __page_aligned_data;

/* Time that the phone has slept so far; protected by the timekeeper's lock */
static struct timespec vdso_sleep;

/* Lists for install_special_mapping(), each ends with NULL */
static struct page *vdso_data_pages[2];
static struct page *vdso_code_pages[2];

/**
 * vdso_init() - prepare the two pages that every program gets
 *
 * Return: 0
 */
static int __init vdso_init(void)
{
	if (memcmp(&vdso_start, ELFMAG, SELFMAG) ||
	    &vdso_end - &vdso_start != PAGE_SIZE) {
		pr_err("vDSO: it is damaged, programs have to do without\n");
		return 0;
	}

	vdso_data_pages[0] = virt_to_page(&vdso_store);
	vdso_code_pages[0] = virt_to_page(&vdso_start);
	return 0;
}
arch_initcall(vdso_init);

/**
 * arm_vdso_pages() - number of pages that the vDSO needs in a program
 *
 * Return: 2 (data and code), or 0 if there is no vDSO
 */
unsigned int arm_vdso_pages(void)
{
	return vdso_code_pages[0] ? 2 : 0;
}

/**
 * arm_install_vdso() - map the vDSO into a program that is being started
 * @mm:   memory of the program, mmap_sem is held for writing
 * @addr: where to put it, room for arm_vdso_pages()
 *
 * A program also works without it, so errors only mean that it gets none.
 */
void arm_install_vdso(struct mm_struct *mm, unsigned long addr)
{
	mm->context.vdso = 0;
	if (!arm_vdso_pages())
		return;

	if (install_special_mapping(mm, addr, PAGE_SIZE,
				    VM_READ | VM_MAYREAD, vdso_data_pages))
		return;
	if (install_special_mapping(mm, addr + PAGE_SIZE, PAGE_SIZE,
				    VM_READ | VM_EXEC |
				    VM_MAYREAD | VM_MAYWRITE | VM_MAYEXEC,
				    vdso_code_pages))
		return;
	mm->context.vdso = addr + PAGE_SIZE;
}

/**
 * update_vsyscall_sleep() - tell the vDSO how long the phone has slept
 * @sleep: total time in suspend
 *
 * Called right before update_vsyscall(), which publishes it.
 */
void update_vsyscall_sleep(struct timespec *sleep)
{
	vdso_sleep = *sleep;
}

/**
 * vdso_set_base() - store the time of one clock
 * @data:  data for the programs
 * @clock: which one, VDSO_...
 * @sec:   seconds
 * @nsec:  nanoseconds, may be out of range
 */
static void vdso_set_base(struct vdso_data *data, unsigned int clock,
			  time_t sec, s64 nsec)
{
	struct timespec ts;

	set_normalized_timespec(&ts, sec, nsec);
	data->base[clock].sec = ts.tv_sec;
	data->base[clock].nsec = ts.tv_nsec;
}

/**
 * vdso_max_ticks() - for how long can programs work out the time themselves?
 * @clock: clock that is used now
 *
 * The program's calculation has 32 bits for the nanoseconds since the last
 * update and subtracts one second at most, so this must stay below a second,
 * also if NTP lets the clock run faster (up to 11 %).
 *
 * Return: number of ticks, 0 if programs can't read this clock
 */
static u32 vdso_max_ticks(struct clocksource *clock)
{
	static struct clocksource *known;
	static u32 ticks;

	if (clock != known) {
		ticks = 0;
		if (arch_timer_open_to_programs(clock) &&
		    clock->shift > 0 && clock->shift < 32)
			ticks = div_u64((u64)(NSEC_PER_SEC / 8 * 7) <<
					clock->shift, clock->mult);
		known = clock;
	}
	return ticks;
}

/**
 * update_vsyscall() - the timekeeping moved on, publish it to the programs
 * @wall:  time of day at the counter value clock->cycle_last
 * @wtm:   what has to be added to get the time since the start
 * @clock: clock that is used now
 * @mult:  nanoseconds per tick, corrected by NTP
 *
 * The timekeeper's lock is held for writing with interrupts off, so there is
 * only one of these at a time.
 */
void update_vsyscall(struct timespec *wall, struct timespec *wtm,
		     struct clocksource *clock, u32 mult)
{
	struct vdso_data *data = &vdso_store.data;

	data->seq++;
	smp_wmb();	/* everyone sees the odd number before the changes */

	data->max_ticks = vdso_max_ticks(clock);
	data->cycle_low = clock->cycle_last;
	data->cycle_high = clock->cycle_last >> 32;
	data->mult = mult;
	data->shift = clock->shift;
	vdso_set_base(data, VDSO_REALTIME, wall->tv_sec, wall->tv_nsec);
	vdso_set_base(data, VDSO_MONOTONIC, wall->tv_sec + wtm->tv_sec,
		      (s64)wall->tv_nsec + wtm->tv_nsec);
	vdso_set_base(data, VDSO_BOOTTIME,
		      wall->tv_sec + wtm->tv_sec + vdso_sleep.tv_sec,
		      (s64)wall->tv_nsec + wtm->tv_nsec + vdso_sleep.tv_nsec);

	smp_wmb();	/* ... and the changes before the even number */
	data->seq++;
}

/**
 * update_vsyscall_tz() - the time zone of the kernel was set
 */
void update_vsyscall_tz(void)
{
	vdso_store.data.tz_minuteswest = sys_tz.tz_minuteswest;
	vdso_store.data.tz_dsttime = sys_tz.tz_dsttime;
}
