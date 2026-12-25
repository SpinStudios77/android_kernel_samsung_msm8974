#ifndef __LINUX_MSM_LIMITER_H
#define __LINUX_MSM_LIMITER_H

struct cpufreq_policy;

extern unsigned int mpd_enabled;

int cpufreq_set_gov(char *target_gov, unsigned int cpu);
char *cpufreq_get_gov(unsigned int cpu);
int cpufreq_set_freq(unsigned int max_freq, unsigned int min_freq,
			unsigned int cpu);
int cpufreq_get_max(unsigned int cpu);
int cpufreq_get_min(unsigned int cpu);
int cpuinfo_get_max(unsigned int cpu);
int cpuinfo_get_min(unsigned int cpu);
unsigned int msm_limiter_user_max(struct cpufreq_policy *policy,
			unsigned int freq);
unsigned int msm_limiter_user_min(struct cpufreq_policy *policy,
			unsigned int freq);

#endif /* __LINUX_MSM_LIMITER_H */
