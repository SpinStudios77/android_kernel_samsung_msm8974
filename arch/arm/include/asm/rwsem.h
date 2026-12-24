#ifndef __ASM_ARM_RWSEM_H
#define __ASM_ARM_RWSEM_H

#ifndef _LINUX_RWSEM_H
#error "Please don't include <asm/rwsem.h> directly, use <linux/rwsem.h> instead."
#endif

#ifdef __KERNEL__

/*
 * Read/write semaphores for ARMv6 and up, the fast paths of lib/rwsem.c
 *
 * The same as asm-generic/rwsem.h, but with a memory barrier only on the side
 * that needs one: after taking a semaphore and before giving it back. Barriers
 * are slow on Krait, and mmap_sem is taken for every single page fault.
 */

#include <asm/barrier.h>
#include <asm/cmpxchg.h>

#define RWSEM_ACTIVE_MASK		0x0000ffffL
#define RWSEM_UNLOCKED_VALUE		0x00000000L
#define RWSEM_ACTIVE_BIAS		0x00000001L
#define RWSEM_WAITING_BIAS		(-RWSEM_ACTIVE_MASK-1)
#define RWSEM_ACTIVE_READ_BIAS		RWSEM_ACTIVE_BIAS
#define RWSEM_ACTIVE_WRITE_BIAS		(RWSEM_WAITING_BIAS + RWSEM_ACTIVE_BIAS)

/**
 * rwsem_add_unordered() - change the counter, without any memory barrier
 * @delta: what to add
 * @sem:   the semaphore
 *
 * Return: the new value
 */
static inline long rwsem_add_unordered(long delta, struct rw_semaphore *sem)
{
	unsigned long failed;
	long val;

	__asm__ __volatile__(
"1:	ldrex	%0, [%3]\n"
"	add	%0, %0, %4\n"
"	strex	%1, %0, [%3]\n"
"	teq	%1, #0\n"
"	bne	1b"
	: "=&r" (val), "=&r" (failed), "+Qo" (sem->count)
	: "r" (&sem->count), "Ir" (delta)
	: "cc");
	return val;
}

/**
 * __down_read() - take a semaphore for reading, sleep until it is possible
 * @sem: the semaphore
 */
static inline void __down_read(struct rw_semaphore *sem)
{
	if (unlikely(rwsem_add_unordered(RWSEM_ACTIVE_READ_BIAS, sem) <= 0))
		rwsem_down_read_failed(sem);
	smp_mb();
}

/**
 * __down_read_trylock() - take a semaphore for reading if that is possible now
 * @sem: the semaphore
 *
 * Return: 1 if it was taken, otherwise 0
 */
static inline int __down_read_trylock(struct rw_semaphore *sem)
{
	unsigned long failed;
	long val;

	__asm__ __volatile__(
"1:	ldrex	%0, [%3]\n"
"	adds	%0, %0, #1\n"
"	ble	2f\n"
"	strex	%1, %0, [%3]\n"
"	teq	%1, #0\n"
"	bne	1b\n"
"2:"
	: "=&r" (val), "=&r" (failed), "+Qo" (sem->count)
	: "r" (&sem->count)
	: "cc");
	if (val <= 0)
		return 0;
	smp_mb();
	return 1;
}

/**
 * __down_write_nested() - take a semaphore for writing, sleep until it is
 * possible
 * @sem:      the semaphore
 * @subclass: for lock debugging, not used here
 */
static inline void __down_write_nested(struct rw_semaphore *sem, int subclass)
{
	if (unlikely(rwsem_add_unordered(RWSEM_ACTIVE_WRITE_BIAS, sem) !=
		     RWSEM_ACTIVE_WRITE_BIAS))
		rwsem_down_write_failed(sem);
	smp_mb();
}

/**
 * __down_write() - take a semaphore for writing, sleep until it is possible
 * @sem: the semaphore
 */
static inline void __down_write(struct rw_semaphore *sem)
{
	__down_write_nested(sem, 0);
}

/**
 * __down_write_trylock() - take a semaphore for writing if that is possible now
 * @sem: the semaphore
 *
 * Return: 1 if it was taken, otherwise 0
 */
static inline int __down_write_trylock(struct rw_semaphore *sem)
{
	return cmpxchg(&sem->count, RWSEM_UNLOCKED_VALUE,
		       RWSEM_ACTIVE_WRITE_BIAS) == RWSEM_UNLOCKED_VALUE;
}

/**
 * __up_read() - give a semaphore back after reading
 * @sem: the semaphore
 */
static inline void __up_read(struct rw_semaphore *sem)
{
	long val;

	smp_mb();
	val = rwsem_add_unordered(-RWSEM_ACTIVE_READ_BIAS, sem);
	if (unlikely(val < -1 && (val & RWSEM_ACTIVE_MASK) == 0))
		rwsem_wake(sem);
}

/**
 * __up_write() - give a semaphore back after writing
 * @sem: the semaphore
 */
static inline void __up_write(struct rw_semaphore *sem)
{
	smp_mb();
	if (unlikely(rwsem_add_unordered(-RWSEM_ACTIVE_WRITE_BIAS, sem) < 0))
		rwsem_wake(sem);
}

/**
 * __downgrade_write() - keep a semaphore that was taken for writing, but only
 * for reading from now on
 * @sem: the semaphore
 */
static inline void __downgrade_write(struct rw_semaphore *sem)
{
	smp_mb();
	if (unlikely(rwsem_add_unordered(-RWSEM_WAITING_BIAS, sem) < 0))
		rwsem_downgrade_wake(sem);
}

/**
 * rwsem_atomic_add() - change the counter; for lib/rwsem.c
 * @delta: what to add
 * @sem:   the semaphore
 */
static inline void rwsem_atomic_add(long delta, struct rw_semaphore *sem)
{
	rwsem_add_unordered(delta, sem);
}

/**
 * rwsem_atomic_update() - change the counter, fully ordered; for lib/rwsem.c
 * @delta: what to add
 * @sem:   the semaphore
 *
 * Return: the new value
 */
static inline long rwsem_atomic_update(long delta, struct rw_semaphore *sem)
{
	long val;

	smp_mb();
	val = rwsem_add_unordered(delta, sem);
	smp_mb();
	return val;
}

#endif /* __KERNEL__ */
#endif /* __ASM_ARM_RWSEM_H */
