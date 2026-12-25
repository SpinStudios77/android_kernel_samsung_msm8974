/* Copyright (c) 2010-2014, The Linux Foundation. All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 and
 * only version 2 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 */
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/devfreq.h>
#include <linux/math64.h>
#include <linux/spinlock.h>
#include <linux/slab.h>
#include <linux/io.h>
#include <linux/ftrace.h>
#include <linux/msm_adreno_devfreq.h>
#ifdef CONFIG_STATE_NOTIFIER
#include <linux/state_notifier.h>
static struct notifier_block adreno_tz_state_notif;
#endif
#include <mach/scm.h>
#include "governor.h"

static DEFINE_SPINLOCK(tz_lock);

/*
 * FLOOR is 5msec to capture up to 3 re-draws
 * per frame for 60fps content.
 */
#define FLOOR		        5000
/*
 * MIN_BUSY is 1 msec for the sample to be sent
 */
#define MIN_BUSY		1000
#define LONG_FLOOR		50000
#define HIST			5
#define TARGET			80
#define CAP			75

/*
 * Use BUSY_BIN to check for fully busy rendering
 * intervals that may need early intervention when
 * seen with LONG_FRAME lengths
 */
#define BUSY_BIN		95
#define LONG_FRAME		25000

/*
 * CEILING is 50msec, larger than any standard
 * frame length, but less than the idle timer.
 */
#define CEILING			50000
#define TZ_RESET_ID		0x3
#define TZ_UPDATE_ID		0x4
#define TZ_INIT_ID		0x6

#define DEVFREQ_ADRENO_TZ	"msm-adreno-tz"
#define TAG "msm_adreno_tz: "

static unsigned int tz_target = TARGET;
static unsigned int tz_cap = CAP;

/* Boolean to detect if panel has gone off */
static bool power_suspended = false;

/* Decide in local_decision() instead of in TrustZone */
static bool local = true;
module_param(local, bool, 0644);

/*
 * Levels at the fast end that need the same voltage: 600 and 550 MHz. The work
 * costs the same on both, so only the fastest one that is allowed gets used.
 */
#define LOCAL_FAST		2

/*
 * The next three have one number for all of these levels together, then one for
 * each slower level.
 */
/* Load in percent from which on each level is too slow, the fastest one first */
static unsigned int local_up[] = { 100, 82, 45 };
module_param_array(local_up, uint, NULL, 0644);

/* Load in percent up to which the next slower level is certainly enough */
static unsigned int local_down[] = { 42, 20, 0 };
module_param_array(local_down, uint, NULL, 0644);

/* Load in percent up to which the next slower level is worth a try */
static unsigned int local_try[] = { 66, 25, 0 };
module_param_array(local_try, uint, NULL, 0644);

/*
 * If the user has given the second fastest level less voltage than the fastest
 * one, these two aren't the same any more: load in percent from which on the
 * second one is too slow, and up to which it is enough.
 */
static unsigned int local_split[] = { 90, 75 };
module_param_array(local_split, uint, NULL, 0644);

/* Shortest time to judge the load, about a frame at 60 Hz */
#define LOCAL_WINDOW		15000
/* So many decisions in a row have to agree before the GPU gets slower */
#define LOCAL_CALM		4
/* Decisions until the slower level is tried (again), doubled by failures */
#define LOCAL_WAIT_MIN		16
#define LOCAL_WAIT_MAX		1024

/**
 * local_decision() - choose a power level from the load
 * @priv: what kgsl says about the levels
 * @level: current level, 0 is the fastest one
 * @slowest: number of the slowest level
 * @total: microseconds since the last decision
 * @busy: microseconds of these in which the GPU was busy
 *
 * TrustZone's algorithm only knows the clocks. On MSM8974 the same work takes
 * about 30 percent more energy at 550 MHz than at 320 MHz, but the same at
 * 200 MHz as at 320 MHz (battery voltage under load, SM-N9005). So 320 MHz is
 * the level to be on. 200 MHz is only good for tiny loads, and 550 MHz for
 * frames that wouldn't be ready in time otherwise.
 *
 * 600 MHz need the same voltage as 550 MHz, so they cost the same for each
 * frame. From 320 MHz it goes directly to the fastest level that is allowed,
 * unless the user has changed the voltages.
 *
 * How much longer the work takes on a slower level depends on how often the
 * GPU waits for the memory: at 320 MHz it is between 1.2 and 1.7 times. If
 * that decides, the slower level is tried. When it turns out to be too slow,
 * the next try comes after twice the time.
 *
 * Return: number of levels to go, negative for faster ones
 */
static int local_decision(const struct devfreq_msm_adreno_tz_data *priv,
		int level, int slowest, u32 total, u32 busy)
{
	static unsigned int calm, wait = LOCAL_WAIT_MIN, since = LOCAL_WAIT_MAX;
	static bool tried;
	unsigned int load, scale;
	int i = clamp_t(int, level - (LOCAL_FAST - 1), 0,
			ARRAY_SIZE(local_up) - 1);

	while (total >= 1 << 24) {
		total >>= 1;
		busy >>= 1;
	}
	load = busy * 100 / total;
	if (since < LOCAL_WAIT_MAX)
		since++;

	/*
	 * kgsl refuses levels above the limits of the user and of the thermal
	 * daemon. Try now and then whether the limit is still there.
	 */
	if (level > 0 && level < LOCAL_FAST && since >= LOCAL_WAIT_MIN &&
			load > (priv->split ? local_split[0] : local_try[0])) {
		calm = since = 0;
		return -level;
	}
	if (level == 0 && priv->split) {
		if (load > local_split[1])
			calm = 0;
		else if (++calm >= LOCAL_CALM) {
			calm = since = 0;
			return 1;
		}
		return 0;
	}
	if (level >= LOCAL_FAST && load >= local_up[i]) {
		/* Too slow. If that was a try, be more patient with the next. */
		if (tried && since < LOCAL_WAIT_MIN)
			wait = min_t(unsigned int, wait * 2, LOCAL_WAIT_MAX);
		tried = false;
		calm = since = 0;
		return level == LOCAL_FAST && !priv->split ? -level : -1;
	}
	if (tried && since >= LOCAL_WAIT_MIN) {
		/* The slower level has been good enough for a while */
		tried = false;
		wait = LOCAL_WAIT_MIN;
	}
	/* Level 0 and 1 have a common number, see LOCAL_FAST. */
	scale = priv->scale[max(level, LOCAL_FAST - 1)];
	if (level >= slowest || load > local_try[i] * scale / 100) {
		calm = 0;
		return 0;
	}
	if (load > local_down[i] * scale / 100 && since < wait)
		return 0;
	if (++calm < LOCAL_CALM)
		return 0;
	tried = load > local_down[i] * scale / 100;
	calm = since = 0;
	return level < LOCAL_FAST ? LOCAL_FAST - level : 1;
}

/* Trap into the TrustZone, and call funcs there. */
static int __secure_tz_entry2(u32 cmd, u32 val1, u32 val2)
{
	int ret;
	spin_lock(&tz_lock);
	/* sync memory before sending the commands to tz*/
	__iowmb();
	ret = scm_call_atomic2(SCM_SVC_IO, cmd, val1, val2);
	spin_unlock(&tz_lock);
	return ret;
}

static int __secure_tz_entry3(u32 cmd, u32 val1, u32 val2, u32 val3)
{
	int ret;
	spin_lock(&tz_lock);
	/* sync memory before sending the commands to tz*/
	__iowmb();
	ret = scm_call_atomic3(SCM_SVC_IO, cmd, val1, val2, val3);
	spin_unlock(&tz_lock);
	return ret;
}

static void _update_cutoff(struct devfreq_msm_adreno_tz_data *priv,
				unsigned int norm_max)
{
	int i;

	priv->bus.max = norm_max;
	for (i = 0; i < priv->bus.num; i++) {
		priv->bus.up[i] = priv->bus.p_up[i] * norm_max / 100;
		priv->bus.down[i] = priv->bus.p_down[i] * norm_max / 100;
	}
}

#ifdef CONFIG_ADRENO_IDLER

extern int adreno_idler(struct devfreq_dev_status stats, struct devfreq *devfreq,
	 	 unsigned long *freq);
#endif

static int tz_get_target_freq(struct devfreq *devfreq, unsigned long *freq,
				u32 *flag)
{
	int result = 0;
	struct devfreq_msm_adreno_tz_data *priv = devfreq->data;
	struct devfreq_dev_status stats;
	struct xstats b;
	int val = 0, level = 0, min_level = 0, max_level = 0;
	int act_level;
	int norm_cycles;
	int gpu_percent;
	static int busy_bin, frame_flag;

	if (priv->bus.num)
		stats.private_data = &b;
	else
		stats.private_data = NULL;

	result = devfreq->profile->get_dev_status(devfreq->dev.parent, &stats);
	if (result) {
		pr_err(TAG "get_status failed %d\n", result);
		return result;
	}

	/* Prevent overflow */
	if (stats.busy_time >= (1 << 24) || stats.total_time >= (1 << 24)) {
		stats.busy_time >>= 7;
		stats.total_time >>= 7;
	}

	*freq = stats.current_frequency;
	*flag = 0;
	/*
	 * Force to use & record as min freq when system has
	 * entered pm-suspend or screen-off state.
	 */
	if (power_suspended) {
		*freq = devfreq->min_freq;
		return 0;
	}

#ifdef CONFIG_ADRENO_IDLER
	if (adreno_idler(stats, devfreq, freq)) {
		/* adreno_idler has asked to bail out now */
		return 0;
	}
#endif

	priv->bin.total_time += stats.total_time;
	priv->bin.busy_time += stats.busy_time;
	if (priv->bus.num) {
		priv->bus.total_time += stats.total_time;
		priv->bus.gpu_time += stats.busy_time;
		priv->bus.ram_time += b.ram_time;
		priv->bus.ram_time += b.ram_wait;
	}

	/*
	 * Do not waste CPU cycles running this algorithm if
	 * the GPU just started, or if less than FLOOR time
	 * has passed since the last run or the gpu hasn't been
	 * busier than MIN_BUSY.
	 */
	if ((stats.total_time == 0) ||
		(priv->bin.total_time < (local ? LOCAL_WINDOW : FLOOR)) ||
		(unsigned int) priv->bin.busy_time < MIN_BUSY) {
		return 0;
	}

	if ((stats.busy_time * 100 / stats.total_time) > BUSY_BIN) {
		busy_bin += stats.busy_time;
		if (stats.total_time > LONG_FRAME)
			frame_flag = 1;
	} else {
		busy_bin = 0;
		frame_flag = 0;
	}

	level = devfreq_get_freq_level(devfreq, stats.current_frequency);
	min_level = devfreq->profile->max_state - 1;
	max_level = 0;
	if (level < 0) {
		pr_err(TAG "bad freq %ld\n", stats.current_frequency);
		return level;
	}

	/*
	 * If there is an extended block of busy processing,
	 * increase frequency.  Otherwise run the normal algorithm.
	 */
	if (priv->bin.busy_time > CEILING ||
		(busy_bin > CEILING && frame_flag)) {
		val = -1 * (level - max_level);
		busy_bin = 0;
		frame_flag = 0;
	} else if (local) {
		val = local_decision(priv, level, min_level,
				priv->bin.total_time,
				priv->bin.busy_time);
	} else {
		val = __secure_tz_entry3(TZ_UPDATE_ID,
				level,
				priv->bin.total_time,
				priv->bin.busy_time);
	}
	priv->bin.total_time = 0;
	priv->bin.busy_time = 0;

	/*
	 * If the decision is to move to a different level, make sure the GPU
	 * frequency changes.
	 */
	if (val) {
		level += val;
		level = max_t(int, level, max_level);
		level = min_t(int, level, min_level);
		goto clear;
	}
	if (priv->bus.total_time < LONG_FLOOR)
		goto end;
	norm_cycles = (unsigned int)priv->bus.ram_time /
			(unsigned int) priv->bus.total_time;
	gpu_percent = (100 * (unsigned int)priv->bus.gpu_time) /
			(unsigned int) priv->bus.total_time;
	/*
	 * If there's a new high watermark, update the cutoffs and send the
	 * FAST hint.  Otherwise check the current value against the current
	 * cutoffs.
	 */
	if (norm_cycles > priv->bus.max) {
		_update_cutoff(priv, norm_cycles);
		*flag = DEVFREQ_FLAG_FAST_HINT;
	} else {
		/*
		 * Normalize by gpu_time unless it is a small fraction of
		 * the total time interval.
		 *
		 * GPU votes for IB not AB so don't under vote the system
		 */
		norm_cycles = (100 * norm_cycles) / tz_target;
		act_level = priv->bus.index[level] + b.mod;
		act_level = (act_level < 0) ? 0 : act_level;
		act_level = (act_level >= priv->bus.num) ?
			(priv->bus.num - 1) : act_level;
		if (norm_cycles > priv->bus.up[act_level] &&
			gpu_percent > tz_cap)
			*flag = DEVFREQ_FLAG_FAST_HINT;
		else if (norm_cycles < priv->bus.down[act_level] && level)
			*flag = DEVFREQ_FLAG_SLOW_HINT;
	}

clear:
	priv->bus.total_time = 0;
	priv->bus.gpu_time = 0;
	priv->bus.ram_time = 0;

end:
	*freq = devfreq->profile->freq_table[level];
	return 0;
}

static int tz_notify(struct notifier_block *nb, unsigned long type, void *devp)
{
	int result = 0;
	struct devfreq *devfreq = devp;

	switch (type) {
	case ADRENO_DEVFREQ_NOTIFY_IDLE:
	case ADRENO_DEVFREQ_NOTIFY_RETIRE:
		mutex_lock(&devfreq->lock);
		result = update_devfreq(devfreq);
		mutex_unlock(&devfreq->lock);
		break;
	/* ignored by this governor */
	case ADRENO_DEVFREQ_NOTIFY_SUBMIT:
	default:
		break;
	}
	return notifier_from_errno(result);
}

static int tz_start(struct devfreq *devfreq)
{
	struct devfreq_msm_adreno_tz_data *priv;
	unsigned int tz_pwrlevels[MSM_ADRENO_MAX_PWRLEVELS + 1];
	unsigned int t1, t2 = 2 * HIST;
	int i, out, ret;

	struct msm_adreno_extended_profile *ext_profile = container_of(
					(devfreq->profile),
					struct msm_adreno_extended_profile,
					profile);

	/*
	 * Assuming that we have only one instance of the adreno device
	 * connected to this governor,
	 * can safely restore the pointer to the governor private data
	 * from the container of the device profile
	 */
	devfreq->data = ext_profile->private_data;

	priv = devfreq->data;
	priv->nb.notifier_call = tz_notify;

	out = 1;
	if (devfreq->profile->max_state < MSM_ADRENO_MAX_PWRLEVELS) {
		for (i = 0; i < devfreq->profile->max_state; i++)
			tz_pwrlevels[out++] = devfreq->profile->freq_table[i];
		tz_pwrlevels[0] = i;
	} else {
		pr_err(TAG "tz_pwrlevels[] is too short\n");
		return -EINVAL;
	}

	ret = scm_call(SCM_SVC_DCVS, TZ_INIT_ID, tz_pwrlevels,
			sizeof(tz_pwrlevels), NULL, 0);

	if (ret != 0)
		pr_err(TAG "tz_init failed\n");

	/* Set up the cut-over percentages for the bus calculation. */
	if (priv->bus.num) {
		for (i = 0; i < priv->bus.num; i++) {
			t1 = (u32)(100 * priv->bus.ib[i]) /
					(u32)priv->bus.ib[priv->bus.num - 1];
			priv->bus.p_up[i] = t1 - HIST;
			priv->bus.p_down[i] = t2 - 2 * HIST;
			t2 = t1;
		}
		/* Set the upper-most and lower-most bounds correctly. */
		priv->bus.p_down[0] = 0;
		priv->bus.p_down[1] = (priv->bus.p_down[1] > (2 * HIST)) ?
					priv->bus.p_down[1] : (2 * HIST);
		if (priv->bus.num - 1 >= 0)
			priv->bus.p_up[priv->bus.num - 1] = 100;
		_update_cutoff(priv, priv->bus.max);
	}

	return kgsl_devfreq_add_notifier(devfreq->dev.parent, &priv->nb);
}

static int tz_stop(struct devfreq *devfreq)
{
	struct devfreq_msm_adreno_tz_data *priv = devfreq->data;

	kgsl_devfreq_del_notifier(devfreq->dev.parent, &priv->nb);
	/* leaving the governor and cleaning the pointer to private data */
	devfreq->data = NULL;
	return 0;
}

static int tz_resume(struct devfreq *devfreq)
{
	struct devfreq_dev_profile *profile = devfreq->profile;
	unsigned long freq;

	freq = profile->initial_freq;

	return profile->target(devfreq->dev.parent, &freq, 0);
}

static int tz_suspend(struct devfreq *devfreq)
{
	struct devfreq_msm_adreno_tz_data *priv = devfreq->data;

#ifdef CONFIG_ADRENO_IDLER
	__secure_tz_entry2(TZ_RESET_ID, 0, 0);
#else
	struct devfreq_dev_profile *profile = devfreq->profile;
	unsigned long freq;
#endif

	priv->bin.total_time = 0;
	priv->bin.busy_time = 0;
	priv->bus.total_time = 0;
	priv->bus.gpu_time = 0;
	priv->bus.ram_time = 0;

#ifdef CONFIG_ADRENO_IDLER
	return 0;
#else
	freq = profile->freq_table[profile->max_state - 1];

	return profile->target(devfreq->dev.parent, &freq, 0);
#endif
}

static ssize_t adreno_tz_target_show(struct kobject *kobj,
						struct kobj_attribute *attr,
						char *buf)
{
	return sprintf(buf, "%d\n", tz_target);
}

static ssize_t adreno_tz_target_store(struct kobject *kobj,
					   struct kobj_attribute *attr,
					   const char *buf, size_t count)
{
	unsigned int val;

	sscanf(buf, "%d", &val);
	if (val > 100 || val < tz_cap)
		return -EINVAL;

	tz_target = val;

	return count;
}

static ssize_t adreno_tz_cap_show(struct kobject *kobj,
					       struct kobj_attribute *attr,
					       char *buf)
{
	return sprintf(buf, "%d\n", tz_cap);
}

static ssize_t adreno_tz_cap_store(struct kobject *kobj,
						struct kobj_attribute *attr,
						const char *buf, size_t count)
{
	unsigned int val;

	sscanf(buf, "%d", &val);
	if (val > tz_target)
		return -EINVAL;

	tz_cap = val;

	return count;
}

static struct kobj_attribute target_attribute =
	__ATTR(target, 0664, adreno_tz_target_show, adreno_tz_target_store);
static struct kobj_attribute cap_attribute =
	__ATTR(cap, 0664, adreno_tz_cap_show, adreno_tz_cap_store);

static struct attribute *attrs[] = {
	&target_attribute.attr,
	&cap_attribute.attr,
	NULL,
};

static struct attribute_group attr_group = {
	.attrs = attrs,
	.name = DEVFREQ_ADRENO_TZ,
};

static int tz_handler(struct devfreq *devfreq, unsigned int event, void *data)
{
	int result;
	BUG_ON(devfreq == NULL);

	switch (event) {
	case DEVFREQ_GOV_START:
		result = tz_start(devfreq);
		result = devfreq_policy_add_files(devfreq, attr_group);
		break;

	case DEVFREQ_GOV_STOP:
		devfreq_policy_remove_files(devfreq, attr_group);
		result = tz_stop(devfreq);
		break;

	case DEVFREQ_GOV_SUSPEND:
		result = tz_suspend(devfreq);
		break;

	case DEVFREQ_GOV_RESUME:
		result = tz_resume(devfreq);
		break;

	case DEVFREQ_GOV_INTERVAL:
		/* ignored, this governor doesn't use polling */
	default:
		result = 0;
		break;
	}

	return result;
}

static struct devfreq_governor msm_adreno_tz = {
	.name = "msm-adreno-tz",
	.get_target_freq = tz_get_target_freq,
	.event_handler = tz_handler,
};

#ifdef CONFIG_STATE_NOTIFIER
static int state_notifier_callback(struct notifier_block *this,
				unsigned long event, void *data)
{
	switch (event) {
		case STATE_NOTIFIER_ACTIVE:
			power_suspended = false;
			break;
		case STATE_NOTIFIER_SUSPEND:
			power_suspended = true;
			break;
		default:
			break;
	}

	return NOTIFY_OK;
}
#endif

static int __init msm_adreno_tz_init(void)
{
#ifdef CONFIG_STATE_NOTIFIER
	adreno_tz_state_notif.notifier_call = state_notifier_callback;
	if (state_register_client(&adreno_tz_state_notif))
		pr_err("%s: Failed to register State notifier callback\n",
			__func__);
#endif
	return devfreq_add_governor(&msm_adreno_tz);
}
subsys_initcall(msm_adreno_tz_init);

static void __exit msm_adreno_tz_exit(void)
{
	int ret;

#ifdef CONFIG_STATE_NOTIFIER
	state_unregister_client(&adreno_tz_state_notif);
	adreno_tz_state_notif.notifier_call = NULL;
#endif
	ret = devfreq_remove_governor(&msm_adreno_tz);
	if (ret)
		pr_err(TAG "failed to remove governor %d\n", ret);

	return;
}

module_exit(msm_adreno_tz_exit);

MODULE_LICENSE("GPLv2");
