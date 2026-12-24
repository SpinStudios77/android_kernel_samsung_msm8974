#ifndef __ASM_VDSO_DATAPAGE_H
#define __ASM_VDSO_DATAPAGE_H

#ifdef __KERNEL__
#ifndef __ASSEMBLY__

#include <linux/types.h>
#include <asm/page.h>

/* The clocks that programs can work out themselves */
enum {
	VDSO_REALTIME,		/* time of day, 0 like CLOCK_REALTIME */
	VDSO_MONOTONIC,		/* time since the start without sleep, 1 too */
	VDSO_BOOTTIME,		/* time since the start, with sleep */
	VDSO_CLOCKS
};

/**
 * struct vdso_data - what programs need to work out the time
 * @seq:        odd while the kernel writes; goes up by two with every update
 * @max_ticks:  the calculation is only valid below this number of ticks after
 *              the last update (almost a second); 0 if the kernel's clock is not
 *              the counter that programs can read
 * @cycle_low:  value of the counter at which the times in @base were true
 * @cycle_high: its upper half
 * @mult:       nanoseconds per tick of the counter, times 2^@shift
 * @shift:      see @mult, 1 to 31
 * @base:       time of each clock at that moment, tidied up (nsec < 1 s)
 * @tz_minuteswest: time zone of the kernel for gettimeofday()
 * @tz_dsttime: the same, kind of summer time
 *
 * The kernel changes it with every timer tick, programs only read it. It fits
 * into one cache line on purpose.
 */
struct vdso_data {
	u32 seq;
	u32 max_ticks;
	u32 cycle_low;
	u32 cycle_high;
	u32 mult;
	u32 shift;
	struct {
		u32 sec;
		u32 nsec;
	} base[VDSO_CLOCKS];
	u32 tz_minuteswest;
	u32 tz_dsttime;
};

/* The page that is mapped into every program, right before the code */
union vdso_data_store {
	struct vdso_data data;
	u8 page[PAGE_SIZE];
};

#endif /* !__ASSEMBLY__ */
#endif /* __KERNEL__ */
#endif /* __ASM_VDSO_DATAPAGE_H */
