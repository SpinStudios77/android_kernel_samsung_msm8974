/*
 * Dynamic Hotplug for Galaxy Note 3 Snapdragon Devices.
 *
 * Copyright (C) 2013 Stratos Karafotis <stratosk@semaphore.gr> (dyn_hotplug for mako)
 * Copyright (C) 2014-2016 engstk <eng.stk@sapo.pt>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 */

#define DEBUG 0
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/cpu.h>
#include <linux/workqueue.h>
#include <linux/sched.h>
#include <linux/timer.h>
#include <linux/cpufreq.h>
#ifdef CONFIG_STATE_NOTIFIER
#include <linux/state_notifier.h>
#endif
#include <linux/delay.h>
#include <linux/slab.h>

#define BLU_PLUG_ENABLED 	0
#define INIT_DELAY		20000
#define DELAY			100
#define UP_THRESHOLD		85
#define MIN_ONLINE		1
#define MAX_ONLINE		4
#define DEF_DOWN_TIMER_CNT	8
#define DEF_UP_TIMER_CNT	2
#define MAX_CORES_SCREENOFF 	3
#define DEF_PLUG_THRESHOLD 	60
#define MAX_BOOST_MS		5000

static unsigned int blu_plug_enabled = BLU_PLUG_ENABLED;
static unsigned int up_threshold = UP_THRESHOLD;
static unsigned int delay = DELAY;
static unsigned int min_online = MIN_ONLINE;
static unsigned int max_online = MAX_ONLINE;
static unsigned int down_timer;
static unsigned int up_timer;
static unsigned int down_timer_cnt = DEF_DOWN_TIMER_CNT;
static unsigned int up_timer_cnt = DEF_UP_TIMER_CNT;
static unsigned int max_cores_screenoff = MAX_CORES_SCREENOFF;
static unsigned int plug_threshold[MAX_ONLINE] = {[0 ... MAX_ONLINE-1] = DEF_PLUG_THRESHOLD};

static struct delayed_work dyn_work;
static struct workqueue_struct *dyn_workq;

/* All CPUs stay online until then (in jiffies), 0: no boost, see set_boost_ms() */
static unsigned long boost_until;
static struct work_struct boost_work;
static bool screen_off;
static struct notifier_block notify;

/* Is a boost running? One that is over is forgotten: jiffies start near an overflow and pass it again. */
static bool boost_active(void)
{
	unsigned long end = boost_until;

	if (!end)
		return false;
	if (time_before(jiffies, end))
		return true;

	cmpxchg(&boost_until, end, 0);
	return false;
}

/* Bring online each possible CPU up to max_online cores */
static void __ref up_all(void)
{
	unsigned int cpu;

	for_each_possible_cpu(cpu)
		if (cpu_is_offline(cpu) && num_online_cpus() < max_online)
			cpu_up(cpu);

	down_timer = 0;
}

/* Iterate through possible CPUs and bring online the first offline found */
static void __ref up_one(void)
{
	unsigned int cpu;

	/* All CPUs are online, return */
	if (num_online_cpus() >= max_online)
		goto out;

	cpu = cpumask_next_zero(0, cpu_online_mask);
	if (cpu < nr_cpu_ids)
		cpu_up(cpu);
out:
	down_timer = 0;
	up_timer = 0;
}

/*
 * Take one CPU offline: the one with the highest plug_threshold or, if they are all the same, the last one.
 *
 * It used to be the one with the lowest frequency, so any of them. Android allows its background apps CPUs 0 and 1 only: with CPU 1 offline, all
 * of them were squeezed onto CPU 0, next to nearly all interrupts, while CPUs 2 and 3 had nothing to do.
 */
static inline void down_one(void)
{
	unsigned int cpu;
	unsigned int l_cpu = 0;
	unsigned int p_cpu = 0;
	unsigned int p_thres = 0;
	bool all_equal = false;

	/* Min online CPUs, return */
	if (num_online_cpus() <= min_online)
		goto out;

	for_each_online_cpu(cpu) {
		unsigned int thres = plug_threshold[cpu];
		
		if (!cpu || thres == p_thres) {
			p_thres = thres;
			p_cpu = cpu;
			all_equal = true;
		} else if (thres > p_thres) {
			p_thres = thres;
			p_cpu = cpu;
			all_equal = false;
		}
		
		l_cpu = cpu;
	}

	if (all_equal)
		cpu_down(l_cpu);
	else
		cpu_down(p_cpu);
out:
	down_timer = 0;
	up_timer = 0;
}

/**
 * would_overload - tells whether taking one CPU offline would push the CPUs
 * left online to up_threshold, so the same load would plug it straight back in.
 * @online_cpus: number of CPUs online now
 * @avg_load: their average load in percent
 *
 * Return: true if the load spread over online_cpus - 1 CPUs would reach
 * up_threshold (or if only one CPU is online).
 */
static inline bool would_overload(unsigned int online_cpus, unsigned int avg_load)
{
	if (online_cpus <= 1)
		return true;

	return avg_load * online_cpus >= up_threshold * (online_cpus - 1);
}

/*
 * Every DELAY, check the average load of online CPUs. Bring one more CPU
 * online once the average load has been at or above up_threshold for
 * up_timer_cnt samples in a row. Offline one CPU once the load has stayed
 * low enough for down_timer_cnt samples in a row: low enough means the
 * remaining CPUs would stay below up_threshold.
 *
 * Both counts used to be plain delays since the last hotplug, so a single
 * busy sample plugged a CPU in (at idle, the load is measured at the lowest
 * frequency, where a lock screen clock tick reads as 85 %) and any load
 * between the two levels took a CPU down and brought it back about once a
 * second. Every hotplug stalls all CPUs on this kernel (A2DP underflows,
 * jank): 20 changes in 15 s with the screen on and idle, 23 under a steady
 * two-thread load.
 */
static void load_timer(struct work_struct *work)
{
	unsigned int cpu;
	unsigned int avg_load = 0;
	unsigned int online_cpus = num_online_cpus();

	if (boost_active()) {
		up_all();
		up_timer = 0;
		goto again;
	}

	if (down_timer < down_timer_cnt)
		down_timer++;

	if (up_timer < up_timer_cnt)
		up_timer++;

	for_each_online_cpu(cpu)
		avg_load += cpufreq_quick_get_util(cpu);

	avg_load /= online_cpus;

	/* Too busy to lose a CPU: restart the count of low-load samples. */
	if (would_overload(online_cpus, avg_load))
		down_timer = 0;

	/* Not busy enough to need one more: restart the count of high-load samples. */
	if (avg_load < up_threshold)
		up_timer = 0;

#if DEBUG
	pr_debug("%s: avg_load: %u, num_online_cpus: %u\n", __func__, avg_load, num_online_cpus());
	pr_debug("%s: up_timer: %u, down_timer: %u\n", __func__, up_timer, down_timer);
#endif

	if ((avg_load >= up_threshold && up_timer >= up_timer_cnt) ||
		online_cpus < min_online)
		up_one();
	else if (down_timer >= down_timer_cnt || online_cpus > max_online)
		down_one();

again:
	queue_delayed_work_on(0, dyn_workq, &dyn_work, msecs_to_jiffies(delay));
}

/* Bring all CPUs online for a boost, see set_boost_ms() */
static void boost_cpus(struct work_struct *work)
{
	if (blu_plug_enabled && !screen_off && boost_active())
		up_all();
}

#ifdef CONFIG_STATE_NOTIFIER
/* The screen went off: leave max_cores_screenoff CPUs online. The last ones go first, see down_one(). */
static void blu_plug_suspend(void)
{
	int cpu;

	screen_off = true;
	cancel_work_sync(&boost_work);
	cancel_delayed_work_sync(&dyn_work);

	for (cpu = num_possible_cpus() - 1; cpu > 0; cpu--) {
		if (cpu_online(cpu)
			&& num_online_cpus() > max_cores_screenoff)
			cpu_down(cpu);
	}
}

/* The screen is on again: bring all CPUs online and go on measuring the load. */
static void blu_plug_resume(void)
{
	screen_off = false;
	up_all();
	queue_delayed_work_on(0, dyn_workq, &dyn_work, msecs_to_jiffies(delay));
}

static int state_notifier_callback(struct notifier_block *this,
				unsigned long event, void *data)
{
	if (!blu_plug_enabled)
		return NOTIFY_OK;

	switch (event) {
		case STATE_NOTIFIER_ACTIVE:
			blu_plug_resume();
			break;
		case STATE_NOTIFIER_SUSPEND:
			blu_plug_suspend();
			break;
		default:
			break;
	}

	return NOTIFY_OK;
}
#endif

/******************** Module parameters *********************/

/* up_threshold */
static int set_up_threshold(const char *val, const struct kernel_param *kp)
{
	int ret = 0;
	unsigned int i;

	ret = kstrtouint(val, 10, &i);
	if (ret)
		return -EINVAL;

	if (i < 1 || i > 100)
		return -EINVAL;

	up_threshold = i;

	return ret;
}

static struct kernel_param_ops up_threshold_ops = {
	.set = set_up_threshold,
	.get = param_get_uint,
};

module_param_cb(up_threshold, &up_threshold_ops, &up_threshold, 0644);

/* min_online */
static int set_min_online(const char *val, const struct kernel_param *kp)
{
	int ret = 0;
	unsigned int i;

	ret = kstrtouint(val, 10, &i);
	if (ret)
		return -EINVAL;

	if (i < 1 || i > max_online || i > num_possible_cpus())
		return -EINVAL;

	min_online = i;

	return ret;
}

static struct kernel_param_ops min_online_ops = {
	.set = set_min_online,
	.get = param_get_uint,
};

module_param_cb(min_online, &min_online_ops, &min_online, 0644);

/* max_online */
static int set_max_online(const char *val, const struct kernel_param *kp)
{
	int ret = 0;
	unsigned int i;

	ret = kstrtouint(val, 10, &i);
	if (ret)
		return -EINVAL;

	if (i < 1 || i < min_online || i > num_possible_cpus())
		return -EINVAL;

	max_online = i;

	return ret;
}

static struct kernel_param_ops max_online_ops = {
	.set = set_max_online,
	.get = param_get_uint,
};

module_param_cb(max_online, &max_online_ops, &max_online, 0644);

/* max_cores_screenoff */
static int set_max_cores_screenoff(const char *val, const struct kernel_param *kp)
{
	int ret = 0;
	unsigned int i;

	ret = kstrtouint(val, 10, &i);
	if (ret)
		return -EINVAL;

	if (i < 1 || i > max_online || i > num_possible_cpus())
		return -EINVAL;

	if (i > max_online)
		i = max_online;

	max_cores_screenoff = i;

	return ret;
}

static struct kernel_param_ops max_cores_screenoff_ops = {
	.set = set_max_cores_screenoff,
	.get = param_get_uint,
};

module_param_cb(max_cores_screenoff, &max_cores_screenoff_ops, &max_cores_screenoff, 0644);

/* down_timer_cnt */
static int set_down_timer_cnt(const char *val, const struct kernel_param *kp)
{
	int ret = 0;
	unsigned int i;

	ret = kstrtouint(val, 10, &i);
	if (ret)
		return -EINVAL;

	if (i < 1 || i > 50)
		return -EINVAL;
		
	if (i < up_timer_cnt)
		i = up_timer_cnt;

	down_timer_cnt = i;
	
	return ret;
}

static struct kernel_param_ops down_timer_cnt_ops = {
	.set = set_down_timer_cnt,
	.get = param_get_uint,
};

module_param_cb(down_timer_cnt, &down_timer_cnt_ops, &down_timer_cnt, 0644);

/* up_timer_cnt */
static int set_up_timer_cnt(const char *val, const struct kernel_param *kp)
{
	int ret = 0;
	unsigned int i;

	ret = kstrtouint(val, 10, &i);
	if (ret)
		return -EINVAL;

	if (i < 1 || i > 50)
		return -EINVAL;

	up_timer_cnt = i;

	return ret;
}

static struct kernel_param_ops up_timer_cnt_ops = {
	.set = set_up_timer_cnt,
	.get = param_get_uint,
};

module_param_cb(up_timer_cnt, &up_timer_cnt_ops, &up_timer_cnt, 0644);

/**
 * set_boost_ms - bring all CPUs online now and keep them for a while
 * @val: time in ms, 0 ends it early
 * @kp: not used
 *
 * For Android's power service, when an app opens. The load has to be high for
 * two samples in a row before one more CPU comes online, so the last one came
 * after half a second at best. Meanwhile the app and the system shared two of
 * them: its main thread waited 137 ms for a CPU in a start of 750 ms.
 *
 * Return: 0, or -EINVAL.
 */
static int set_boost_ms(const char *val, const struct kernel_param *kp)
{
	unsigned int ms;

	if (kstrtouint(val, 10, &ms) || ms > MAX_BOOST_MS)
		return -EINVAL;

	boost_until = ms ? (jiffies + msecs_to_jiffies(ms)) | 1 : 0;
	if (ms && blu_plug_enabled && dyn_workq && !screen_off)
		queue_work(dyn_workq, &boost_work);

	return 0;
}

static int get_boost_ms(char *buffer, const struct kernel_param *kp)
{
	unsigned long end = boost_until, now = jiffies;

	return sprintf(buffer, "%u", end && time_before(now, end) ?
		       jiffies_to_msecs(end - now) : 0);
}

static struct kernel_param_ops boost_ms_ops = {
	.set = set_boost_ms,
	.get = get_boost_ms,
};

module_param_cb(boost_ms, &boost_ms_ops, NULL, 0644);

/* plug_threshold */
module_param_array(plug_threshold, uint, NULL, 0644);

/***************** end of module parameters *****************/

static int dyn_hp_init(void)
{
	if (!blu_plug_enabled) {
		return 0;
		pr_info("%s: disabled\n", __func__);
	}

#ifdef CONFIG_STATE_NOTIFIER
	notify.notifier_call = state_notifier_callback;
	if (state_register_client(&notify))
		pr_err("%s: Failed to register state notifier callback\n",
			__func__);
#endif

	dyn_workq = alloc_workqueue("dyn_hotplug_workqueue", WQ_HIGHPRI | WQ_FREEZABLE, 0);
	if (!dyn_workq)
		return -ENOMEM;

	INIT_WORK(&boost_work, boost_cpus);
	INIT_DELAYED_WORK(&dyn_work, load_timer);
	queue_delayed_work_on(0, dyn_workq, &dyn_work, msecs_to_jiffies(INIT_DELAY));

	pr_info("%s: activated\n", __func__);

	return 0;
}

static void __ref dyn_hp_exit(void)
{
	int cpu;

	cancel_work_sync(&boost_work);
	cancel_delayed_work_sync(&dyn_work);

#ifdef CONFIG_STATE_NOTIFIER
	state_unregister_client(&notify);
#endif

	destroy_workqueue(dyn_workq);

	/* Wake up all the sibling cores */
	for_each_possible_cpu(cpu)
		if (!cpu_online(cpu))
			cpu_up(cpu);
	
	pr_info("%s: deactivated\n", __func__);
}

/* enabled */
static int set_enabled(const char *val, const struct kernel_param *kp)
{
	int ret = 0;
	unsigned int i;

	ret = kstrtouint(val, 10, &i);
	if (ret)
		return -EINVAL;

	if (i < 0 || i > 1)
		return -EINVAL;

	if (i == blu_plug_enabled)
		return ret;

	blu_plug_enabled = i;

	if (blu_plug_enabled)
		ret = dyn_hp_init();
	else
		dyn_hp_exit();

	return ret;
}

static struct kernel_param_ops enabled_ops = {
	.set = set_enabled,
	.get = param_get_uint,
};

module_param_cb(enabled, &enabled_ops, &blu_plug_enabled, 0644);

MODULE_AUTHOR("Stratos Karafotis <stratosk@semaphore.gr");
MODULE_AUTHOR("engstk <eng.stk@sapo.pt>");
MODULE_DESCRIPTION("'dyn_hotplug' - A dynamic hotplug driver for Galaxy Note 3 Snapdragon Devices");
MODULE_LICENSE("GPLv2");

late_initcall(dyn_hp_init);
module_exit(dyn_hp_exit);
