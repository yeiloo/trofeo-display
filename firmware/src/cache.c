#include "cache.h"
#include "gp328xxa_regs.h"

#ifndef TDOF_CACHE_MODE
#define TDOF_CACHE_MODE 0
#endif

#define ARM_MMU_ENABLE 1u
#define ARM_DCACHE_ENABLE (1u << 2)
#define ARM_ICACHE_ENABLE (1u << 12)
#define L1_SECTION (2u | (1u << 4) | (3u << 10)) /* domain 0, full access */
#define L1_BUFFERABLE (1u << 2)
#define L1_CACHEABLE (1u << 3)

#if TDOF_CACHE_MODE == 2
static uint32_t section_table[4096]
    __attribute__((section(".mmu_table"), aligned(16384), used));

static void enable_data_cache(void) {
    /* Identity map the address space. Only private code, data and stacks in
     * the first MiB are cacheable. The remaining DDR is shared with DMA.
     */
    for (uint32_t section = 0; section < 4096u; ++section) {
        uint32_t attributes = L1_SECTION;
        if (section == 0u) {
            attributes |= L1_CACHEABLE | L1_BUFFERABLE;
        } else if (section < 8u) {
            attributes |= L1_BUFFERABLE;
        }
        section_table[section] = (section << 20) | attributes;
    }
    arm_drain_writes();
    uint32_t zero = 0u;
    uint32_t domain0_client = 1u;
    uint32_t table = (uint32_t)(uintptr_t)section_table;
    __asm__ volatile(
        "mcr p15, 0, %0, c7, c6, 0\n\t" /* invalidate D-cache */
        "mcr p15, 0, %0, c8, c7, 0\n\t" /* invalidate unified TLB */
        "mcr p15, 0, %1, c2, c0, 0\n\t" /* TTBR */
        "mcr p15, 0, %2, c3, c0, 0"     /* DACR */
        : : "r"(zero), "r"(table), "r"(domain0_client) : "memory");
}
#endif

void cache_init(void) {
#if TDOF_CACHE_MODE > 0
    uint32_t control = arm_control();
    /* Preserve an existing bootloader map if it has already enabled the MMU. */
    if (control & (ARM_MMU_ENABLE | ARM_DCACHE_ENABLE)) {
        return;
    }
    uint32_t zero = 0u;
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0" : : "r"(zero) : "memory");
    control |= ARM_ICACHE_ENABLE;
#if TDOF_CACHE_MODE == 2
    enable_data_cache();
    control |= ARM_MMU_ENABLE | ARM_DCACHE_ENABLE;
#endif
    __asm__ volatile(
        "mcr p15, 0, %0, c1, c0, 0\n\t"
        "nop\n\t"
        "nop\n\t"
        "nop"
        : : "r"(control) : "memory");
#endif
}
