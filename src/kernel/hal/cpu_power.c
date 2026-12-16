#include "cpu_power.h"
#include "cpu.h"
#include <stdint.h>

extern void print_serial(const char *str);
extern void k_itoa(int n, char *s);

// Intel MSRs & CPUID.06H bits (matching Linux arch/x86/include/asm/msr-index.h)
#define MSR_IA32_MISC_ENABLE             0x000001A0U
#define MSR_IA32_MISC_ENABLE_TURBO_DIS   (1ULL << 38)

#define MSR_PM_ENABLE                    0x00000770U
#define MSR_HWP_CAPABILITIES             0x00000771U
#define MSR_HWP_INTERRUPT                0x00000773U
#define MSR_HWP_REQUEST                  0x00000774U

#define CPUID6_IDA_BIT                   (1U << 1)
#define CPUID6_HWP_BIT                   (1U << 7)
#define CPUID6_HWP_NOTIFY_BIT            (1U << 8)
#define CPUID6_HWP_EPP_BIT               (1U << 10)

// AMD MSRs & CPUID bits (matching Linux arch/x86/include/asm/msr-index.h)
#define MSR_K7_HWCR                      0xC0010015U
#define MSR_K7_HWCR_CPB_DIS              (1ULL << 25)

#define MSR_AMD_CPPC_CAP1                0xC00102B0U
#define MSR_AMD_CPPC_ENABLE              0xC00102B1U
#define MSR_AMD_CPPC_REQ                 0xC00102B3U

#define CPUID_80000007_EDX_CPB           (1U << 9)
#define CPUID_80000008_EBX_CPPC          (1U << 27)

static inline void cpuid_query(uint32_t leaf, uint32_t subleaf,
                               uint32_t *eax, uint32_t *ebx,
                               uint32_t *ecx, uint32_t *edx) {
    __asm__ volatile("cpuid"
                     : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
                     : "a"(leaf), "c"(subleaf));
}

static void intel_power_init_core(uint32_t max_leaf, int is_bsp) {
    if (max_leaf < 0x06U) return;

    uint32_t eax6 = 0, ebx6 = 0, ecx6 = 0, edx6 = 0;
    cpuid_query(0x06U, 0U, &eax6, &ebx6, &ecx6, &edx6);

    // Clear IA32_MISC_ENABLE.TURBO_DISABLE (bit 38) if IDA is supported and firmware left it set.
    if (eax6 & CPUID6_IDA_BIT) {
        uint64_t misc = rdmsr(MSR_IA32_MISC_ENABLE);
        if (misc & MSR_IA32_MISC_ENABLE_TURBO_DIS) {
            wrmsr(MSR_IA32_MISC_ENABLE, misc & ~MSR_IA32_MISC_ENABLE_TURBO_DIS);
        }
    }

    if (!(eax6 & CPUID6_HWP_BIT)) {
        if (is_bsp) {
            print_serial("CPU_POWER: Intel CPU without HWP (Turbo IDA check done)\n");
        }
        return;
    }

    // Mask HWP notification interrupts before enabling HWP (mirrors intel_pstate_hwp_enable).
    if (eax6 & CPUID6_HWP_NOTIFY_BIT) {
        wrmsr(MSR_HWP_INTERRUPT, 0ULL);
    }

    if (!(rdmsr(MSR_PM_ENABLE) & 1ULL)) {
        wrmsr(MSR_PM_ENABLE, 1ULL);
    }

    uint64_t cap = rdmsr(MSR_HWP_CAPABILITIES);
    uint8_t highest    = (uint8_t)(cap & 0xFFU);
    uint8_t guaranteed = (uint8_t)((cap >> 8) & 0xFFU);
    uint8_t lowest     = (uint8_t)((cap >> 24) & 0xFFU);

    if (highest == 0) return;

    // Allow full dynamic range [lowest .. highest] with desired=0 (autonomous) and EPP=0x00
    // (Performance) so cores boost to Turbo immediately on load without thermal-throttling idle cores.
    uint8_t min_perf = (lowest > 0 && lowest <= highest) ? lowest : highest;
    uint64_t req = rdmsr(MSR_HWP_REQUEST);

    if (eax6 & CPUID6_HWP_EPP_BIT) {
        req &= ~0xFFFFFFFFULL;
        // EPP = 0x00 (Performance) is already 0 in bits 31:24
    } else {
        req &= ~0x00FFFFFFULL;
    }

    req |= (uint64_t)min_perf;
    req |= ((uint64_t)highest << 8);
    // bits 23:16 (Desired Performance) = 0 -> autonomous selection
    wrmsr(MSR_HWP_REQUEST, req);

    if (is_bsp) {
        char buf[16];
        print_serial("CPU_POWER: Intel HWP enabled (low=");
        k_itoa((int)lowest, buf); print_serial(buf);
        print_serial(", guar=");
        k_itoa((int)guaranteed, buf); print_serial(buf);
        print_serial(", max=");
        k_itoa((int)highest, buf); print_serial(buf);
        print_serial(", EPP=0)\n");
    }
}

static void amd_power_init_core(int is_bsp) {
    uint32_t ext_max = 0, ebx = 0, ecx = 0, edx = 0;
    cpuid_query(0x80000000U, 0U, &ext_max, &ebx, &ecx, &edx);

    // Enable Core Performance Boost (CPB) by clearing MSR_K7_HWCR.CPB_DIS (bit 25).
    if (ext_max >= 0x80000007U) {
        uint32_t a7 = 0, b7 = 0, c7 = 0, d7 = 0;
        cpuid_query(0x80000007U, 0U, &a7, &b7, &c7, &d7);
        if (d7 & CPUID_80000007_EDX_CPB) {
            uint64_t hwcr = rdmsr(MSR_K7_HWCR);
            if (hwcr & MSR_K7_HWCR_CPB_DIS) {
                wrmsr(MSR_K7_HWCR, hwcr & ~MSR_K7_HWCR_CPB_DIS);
            }
        }
    }

    // Enable AMD CPPC MSR interface if supported (Zen 2+ / modern Ryzen laptops).
    if (ext_max >= 0x80000008U) {
        uint32_t a8 = 0, b8 = 0, c8 = 0, d8 = 0;
        cpuid_query(0x80000008U, 0U, &a8, &b8, &c8, &d8);
        if (b8 & CPUID_80000008_EBX_CPPC) {
            if (!(rdmsr(MSR_AMD_CPPC_ENABLE) & 1ULL)) {
                wrmsr(MSR_AMD_CPPC_ENABLE, 1ULL);
            }

            uint64_t cap1 = rdmsr(MSR_AMD_CPPC_CAP1);
            uint8_t lowest  = (uint8_t)(cap1 & 0xFFU);
            uint8_t nominal = (uint8_t)((cap1 >> 16) & 0xFFU);
            uint8_t highest = (uint8_t)((cap1 >> 24) & 0xFFU);

            if (highest > 0) {
                uint8_t min_perf = (lowest > 0 && lowest <= highest) ? lowest : highest;
                uint64_t req = rdmsr(MSR_AMD_CPPC_REQ);
                req &= ~0xFFFFFFFFULL;
                req |= (uint64_t)highest;          // bits 7:0   = MAX_PERF
                req |= ((uint64_t)min_perf << 8);  // bits 15:8  = MIN_PERF
                // bits 23:16 (DES_PERF) = 0 (autonomous), bits 31:24 (EPP) = 0 (performance)
                wrmsr(MSR_AMD_CPPC_REQ, req);

                if (is_bsp) {
                    char buf[16];
                    print_serial("CPU_POWER: AMD CPPC+CPB enabled (low=");
                    k_itoa((int)lowest, buf); print_serial(buf);
                    print_serial(", nom=");
                    k_itoa((int)nominal, buf); print_serial(buf);
                    print_serial(", max=");
                    k_itoa((int)highest, buf); print_serial(buf);
                    print_serial(", EPP=0)\n");
                }
            }
        } else if (is_bsp) {
            print_serial("CPU_POWER: AMD CPB boost checked (no CPPC MSR)\n");
        }
    }
}

void cpu_power_init_core(void) {
    uint32_t max_leaf = 0, ebx = 0, ecx = 0, edx = 0;
    cpuid_query(0U, 0U, &max_leaf, &ebx, &ecx, &edx);

    int is_bsp = (get_core_id() == 0);

    // Never touch hardware P-state/HWP/CPPC MSRs inside a VM hypervisor.
    if (max_leaf >= 1U) {
        uint32_t a1 = 0, b1 = 0, c1 = 0, d1 = 0;
        cpuid_query(1U, 0U, &a1, &b1, &c1, &d1);
        if (c1 & (1U << 31)) {
            if (is_bsp) {
                print_serial("CPU_POWER: Hypervisor detected, skipping HWP/CPPC MSRs\n");
            }
            return;
        }
    }

    // "GenuineIntel" -> EBX="Genu", EDX="ineI", ECX="ntel"
    if (ebx == 0x756e6547U && edx == 0x49656e69U && ecx == 0x6c65746eU) {
        intel_power_init_core(max_leaf, is_bsp);
    // "AuthenticAMD" -> EBX="Auth", EDX="enti", ECX="cAMD"
    } else if (ebx == 0x68747541U && edx == 0x69746e65U && ecx == 0x444d4163U) {
        amd_power_init_core(is_bsp);
    }
}
