#ifndef MSM_ADRENO_DEVFREQ_H
#define MSM_ADRENO_DEVFREQ_H

#include <linux/devfreq.h>
#include <linux/notifier.h>

#define ADRENO_DEVFREQ_NOTIFY_SUBMIT	1
#define ADRENO_DEVFREQ_NOTIFY_RETIRE	2
#define ADRENO_DEVFREQ_NOTIFY_IDLE	3

struct device;

int kgsl_devfreq_add_notifier(struct device *, struct notifier_block *);

int kgsl_devfreq_del_notifier(struct device *, struct notifier_block *);

/* same as KGSL_MAX_PWRLEVELS */
#define MSM_ADRENO_MAX_PWRLEVELS 10

struct xstats {
	u64 ram_time;
	u64 ram_wait;
	int mod;
};

/**
 * struct devfreq_msm_adreno_tz_data - what kgsl and the governor share
 * @nb: tells the governor when the GPU has finished something
 * @bin: times since the last decision about the speed
 * @bus: the same for the bandwidth, and its limits
 * @device_id: number of the GPU
 * @split: the second fastest level needs less voltage than the fastest one
 * @scale: how much load the level after each one can take over, in percent of
 *	what it could with the factory's speeds
 */
struct devfreq_msm_adreno_tz_data {
	struct notifier_block nb;
	struct {
		s64 total_time;
		s64 busy_time;
	} bin;
	struct {
		u64 total_time;
		u64 ram_time;
		u64 gpu_time;
		u32 num;
		u32 max;
		u32 up[MSM_ADRENO_MAX_PWRLEVELS];
		u32 down[MSM_ADRENO_MAX_PWRLEVELS];
		u32 p_up[MSM_ADRENO_MAX_PWRLEVELS];
		u32 p_down[MSM_ADRENO_MAX_PWRLEVELS];
		unsigned int *index;
		uint64_t *ib;
	} bus;
	unsigned int device_id;
	bool split;
	unsigned int scale[MSM_ADRENO_MAX_PWRLEVELS];
};

struct devfreq_conservative_data {
	struct {
		unsigned long total_time;
		unsigned long busy_time;
	} bin;
};

struct msm_adreno_extended_profile {
	struct devfreq_msm_adreno_tz_data *private_data;
	struct devfreq_dev_profile profile;
};

#endif
