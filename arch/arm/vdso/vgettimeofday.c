/*
 * The time without a system call: this code is mapped into every program
 *
 * Follows the vDSO of later ARM kernels (Copyright 2015 Mentor Graphics
 * Corporation, Nathan Lynch), but reads the physical counter like this
 * kernel's own clock, knows CLOCK_BOOTTIME, gets along with one addition per
 * clock and without memory barriers, which are slow on Krait (19 ns each).
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

#include <linux/compiler.h>
#include <linux/time.h>
#include <asm/barrier.h>
#include <asm/page.h>
#include <asm/unistd.h>
#include <asm/vdso_datapage.h>

#ifndef CONFIG_AEABI
#error This code depends on AEABI system call conventions
#endif

/**
 * vdso_page() - find the page with the data of the kernel
 *
 * This code always fits into a single page (vdso.lds.S checks that), the page
 * with the data is mapped right before it.
 *
 * Return: the data
 */
static __always_inline const struct vdso_data *vdso_page(void)
{
	unsigned long here;

	asm("mov %0, pc" : "=r" (here));
	return (const struct vdso_data *)((here & PAGE_MASK) - PAGE_SIZE);
}

/**
 * vdso_read_begin() - start to read the data
 * @data: data of the kernel
 *
 * Waits while the kernel is writing. The branch on the value together with the
 * isb puts everything that follows behind this access, for memory and for the
 * counter.
 *
 * Return: state for vdso_read_retry()
 */
static __always_inline u32 vdso_read_begin(const struct vdso_data *data)
{
	u32 seq;

	while (unlikely((seq = ACCESS_ONCE(data->seq)) & 1))
		cpu_relax();
	isb();
	return seq;
}

/**
 * vdso_read_retry() - did the kernel change the data meanwhile?
 * @data:   data of the kernel
 * @seq:    what vdso_read_begin() returned
 * @result: a value that was calculated from everything that was read
 *
 * The access here must come after the ones before. A dmb would do that, but
 * the processor also keeps the order if the address depends on what was read
 * before. So @result is made part of the address, in a way that has no effect
 * on it.
 *
 * Return: true if everything has to be read again
 */
static __always_inline bool vdso_read_retry(const struct vdso_data *data,
					    u32 seq, u32 result)
{
	u32 zero, now;

	asm volatile("eor	%0, %2, %2\n\t"
		     "ldr	%1, [%3, %0]"
		     : "=&r" (zero), "=r" (now)
		     : "r" (result), "r" (&data->seq), "m" (*data));
	return unlikely(now != seq);
}

/**
 * vdso_ticks() - time since the last update of the kernel's data
 * @data:  data of the kernel
 * @ticks: where to put the number of ticks of the counter
 *
 * Return: true if the number is small enough for vdso_clock()
 */
static __always_inline bool vdso_ticks(const struct vdso_data *data, u32 *ticks)
{
	u32 low, high;

	asm volatile("mrrc	p15, 0, %0, %1, c14\n\t"
		     "subs	%0, %0, %2\n\t"
		     "sbc	%1, %1, %3"
		     : "=&r" (low), "=&r" (high)
		     : "r" (data->cycle_low), "r" (data->cycle_high) : "cc");
	*ticks = low;
	return !high && low < data->max_ticks;
}

/**
 * vdso_clock() - work out the time of a clock
 * @data:  data of the kernel
 * @clock: which one, VDSO_...
 * @ts:    where to put the time
 *
 * This is the same calculation as in the kernel (timekeeping_get_ns() and its
 * callers), so that both always agree. The kernel updates its data with every
 * timer tick, so the numbers are small and 32 bits are enough.
 *
 * Return: false if the kernel has to be asked
 */
static __always_inline bool vdso_clock(const struct vdso_data *data,
				       unsigned int clock, struct timespec *ts)
{
	u32 seq, sec, nsec, ticks, shift;
	u64 ns;

	do {
		seq = vdso_read_begin(data);
		if (unlikely(!vdso_ticks(data, &ticks)))
			return false;
		shift = data->shift;
		ns = (u64)ticks * data->mult;
		sec = data->base[clock].sec;
		nsec = data->base[clock].nsec +
			((u32)ns >> shift | (u32)(ns >> 32) << (32 - shift));
		if (nsec >= NSEC_PER_SEC) {
			nsec -= NSEC_PER_SEC;
			sec++;
		}
	} while (vdso_read_retry(data, seq, sec ^ nsec));

	ts->tv_sec = sec;
	ts->tv_nsec = nsec;
	return true;
}

/**
 * vdso_syscall() - ask the kernel
 * @number: number of the system call
 * @a:      first parameter
 * @b:      second parameter
 *
 * Return: what the kernel returned, 0 or a negative error
 */
static __always_inline long vdso_syscall(long number, long a, long b)
{
	register long r0 asm("r0") = a;
	register long r1 asm("r1") = b;
	register long r7 asm("r7") = number;

	asm volatile("swi #0" : "+r" (r0) : "r" (r1), "r" (r7) : "memory");
	return r0;
}

/**
 * vdso_other_clock() - the clocks that are seldom asked for
 * @id: which clock
 * @ts: where to put the time
 *
 * The coarse clocks show the time of the last timer tick, that is what the
 * kernel's data say. For all others, and if vdso_clock() could not tell, the
 * kernel is asked.
 *
 * Return: 0 or a negative error
 */
static noinline int vdso_other_clock(clockid_t id, struct timespec *ts)
{
	const struct vdso_data *data = vdso_page();
	unsigned int clock;
	u32 seq, sec, nsec;

	if (id != CLOCK_MONOTONIC_COARSE && id != CLOCK_REALTIME_COARSE)
		return vdso_syscall(__NR_clock_gettime, id, (long)ts);

	clock = id == CLOCK_REALTIME_COARSE ? VDSO_REALTIME : VDSO_MONOTONIC;
	do {
		seq = vdso_read_begin(data);
		sec = data->base[clock].sec;
		nsec = data->base[clock].nsec;
	} while (vdso_read_retry(data, seq, sec ^ nsec));
	ts->tv_sec = sec;
	ts->tv_nsec = nsec;
	return 0;
}

/**
 * __vdso_clock_gettime() - clock_gettime() of the C library ends up here
 * @id: which clock
 * @ts: where to put the time
 *
 * Return: 0 or a negative error
 */
int __vdso_clock_gettime(clockid_t id, struct timespec *ts)
{
	unsigned int clock = id;	/* the first two have the same numbers */

	if (unlikely(clock > VDSO_MONOTONIC)) {
		if (id != CLOCK_BOOTTIME)
			return vdso_other_clock(id, ts);
		clock = VDSO_BOOTTIME;
	}
	if (likely(vdso_clock(vdso_page(), clock, ts)))
		return 0;
	return vdso_other_clock(id, ts);
}

/**
 * __vdso_gettimeofday() - gettimeofday() of the C library ends up here
 * @tv: where to put the time, or NULL
 * @tz: where to put the time zone of the kernel, or NULL
 *
 * Return: 0 or a negative error
 */
int __vdso_gettimeofday(struct timeval *tv, struct timezone *tz)
{
	const struct vdso_data *data = vdso_page();
	struct timespec ts;

	if (likely(tv)) {
		if (unlikely(!vdso_clock(data, VDSO_REALTIME, &ts)))
			return vdso_syscall(__NR_gettimeofday, (long)tv,
					    (long)tz);
		tv->tv_sec = ts.tv_sec;
		tv->tv_usec = (u32)ts.tv_nsec / NSEC_PER_USEC;
	}
	if (tz) {
		tz->tz_minuteswest = data->tz_minuteswest;
		tz->tz_dsttime = data->tz_dsttime;
	}
	return 0;
}

/**
 * __aeabi_unwind_cpp_pr0() - the compiler's table for walking up the stack
 * refers to it; never called
 */
void __aeabi_unwind_cpp_pr0(void)
{
}
