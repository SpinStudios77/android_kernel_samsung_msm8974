#ifndef __ASM_VDSO_H
#define __ASM_VDSO_H

#ifdef __KERNEL__
#ifndef __ASSEMBLY__

struct mm_struct;

#ifdef CONFIG_ARM_VDSO
unsigned int arm_vdso_pages(void);
void arm_install_vdso(struct mm_struct *mm, unsigned long addr);
#else
/**
 * arm_vdso_pages() - number of pages that the vDSO needs in a program
 *
 * Return: 0, this kernel has no vDSO
 */
static inline unsigned int arm_vdso_pages(void)
{
	return 0;
}

/**
 * arm_install_vdso() - map the vDSO into a program; nothing to do without one
 * @mm:   memory of the program
 * @addr: where it would go
 */
static inline void arm_install_vdso(struct mm_struct *mm, unsigned long addr)
{
}
#endif /* CONFIG_ARM_VDSO */

#endif /* __ASSEMBLY__ */
#endif /* __KERNEL__ */
#endif /* __ASM_VDSO_H */
