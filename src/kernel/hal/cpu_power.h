#ifndef CPU_POWER_H
#define CPU_POWER_H

// Initialize hardware P-states, Turbo Boost / CPB, and EPP on the calling CPU core.
// Safe on virtualized CPUs (skips hardware MSRs when Hypervisor CPUID bit is set).
void cpu_power_init_core(void);

#endif
