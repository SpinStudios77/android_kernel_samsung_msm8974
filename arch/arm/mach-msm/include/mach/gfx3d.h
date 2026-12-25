/* Copyright (c) 2026, The LineageOS Project
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 and
 * only version 2 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */
#ifndef __MACH_GFX3D_H
#define __MACH_GFX3D_H

#include <linux/errno.h>

/* The voltages the power controller of MSM8974 has for the GPU */
enum gfx3d_step {
	GFX3D_LOW,		/* made for 200 MHz, about 815 mV */
	GFX3D_NOMINAL,		/* made for 320 MHz, about 925 mV */
	GFX3D_TURBO,		/* for no speed of its own, about 960 mV */
	GFX3D_HIGH,		/* made for 550 MHz, about 1020 mV */
	GFX3D_STEPS
};

/**
 * struct gfx3d_info - a speed the GPU can run at
 * @rate: speed in Hz
 * @step: the voltage it gets
 * @factory: the voltage it needs according to the factory's settings
 * @lowest: the lowest voltage with which this speed is possible at all
 */
struct gfx3d_info {
	unsigned long rate;
	int step;
	int factory;
	int lowest;
};

#ifdef CONFIG_ARCH_MSM8974
int gfx3d_get_info(unsigned int index, struct gfx3d_info *info);
int gfx3d_get_step(unsigned long rate);
int gfx3d_set_step(unsigned long rate, int step);
int gfx3d_step_mv(int step);
#else
static inline int gfx3d_get_info(unsigned int index, struct gfx3d_info *info)
{
	return -ENODEV;
}

static inline int gfx3d_get_step(unsigned long rate)
{
	return -ENODEV;
}

static inline int gfx3d_set_step(unsigned long rate, int step)
{
	return -ENODEV;
}

static inline int gfx3d_step_mv(int step)
{
	return 0;
}
#endif

#endif
