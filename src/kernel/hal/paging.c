// paging.c - 64-bit
#include "paging.h"
#include "tlb.h"
#include "../../drivers/ports.h"
#include "../../boot/boot_info.h"
#include "../heap.h"
#include "../string.h"
#include "../syscall.h"
#include "../task.h"
#include "../vm.h"
#include "../crash.h"
#include "isr.h"
#include "cpu.h"
#include "../buddy.h"
#include "../early_memblock.h"

#include "../memmap.h"
#include "../spinlock.h"

extern void print_serial(const char *);

pml4_table_t *kernel_pml4 = 0;
uint64_t kernel_pml4_phys = 0;
int smap_enabled = 0;

volatile uint64_t tlb_invlpg_count = 0;
volatile uint64_t tlb_full_flush_count = 0;
volatile uint64_t tlb_context_switch_flush_count = 0;

// COW (OSTEP Ch. 23) telemetry counters
volatile uint64_t cow_fork_count = 0;
volatile uint64_t cow_shared_pages = 0;
volatile uint64_t cow_break_count = 0;

// Frame Allocator (OSTEP Ch. 18, 23) telemetry counters
volatile uint64_t frame_alloc_count = 0;
volatile uint64_t frame_free_count = 0;
volatile uint64_t frame_live = 0;
volatile uint64_t as_teardown_count = 0;

int frame_in_region(uint64_t phys) {
  return (phys >= mem_frame_start && phys < g_phys_mem_top);
}

void frame_init(void) {
  frame_alloc_count = 0;
  frame_free_count = 0;
  frame_live = 0;
  as_teardown_count = 0;
  buddy_init();
  print_serial("FRAME: Buddy Allocator active (unlimited 64-bit RAM)\n");
}

uint32_t frame_alloc(void) {
  uint64_t phys = kalloc_frames_dma(0);
  if (!phys) {
    print_serial("FRAME: Out of 32-bit physical frames!\n");
    return 0;
  }
  frame_live++;
  frame_alloc_count++;
  return (uint32_t)phys;
}

uint64_t frame_alloc64(void) {
  uint64_t phys = kalloc_frame();
  if (!phys) {
    print_serial("FRAME: Out of physical frames!\n");
    return 0;
  }
  frame_live++;
  frame_alloc_count++;
  return phys;
}

uint32_t frame_alloc_contig(uint32_t n) {
  if (n == 0) return 0;
  if (n == 1) return frame_alloc();

  int order = 0;
  while ((1U << order) < n && order < BUDDY_MAX_ORDER) {
    order++;
  }
  if (order >= BUDDY_MAX_ORDER) return 0;

  uint64_t phys = kalloc_frames_dma(order);
  if (!phys) {
    print_serial("FRAME: Failed to find contiguous frames!\n");
    return 0;
  }
  frame_live += n;
  frame_alloc_count += n;
  return (uint32_t)phys;
}

void frame_free(uint32_t phys) {
  if (!phys) return;
  kfree_frame((uint64_t)phys);
  frame_free_count++;
  if (frame_live > 0) frame_live--;
}

void frame_free64(uint64_t phys) {
  if (!phys) return;
  kfree_frame(phys);
  frame_free_count++;
  if (frame_live > 0) frame_live--;
}

void frame_ref_inc(uint32_t phys) {
  kframe_ref_inc((uint64_t)phys);
}

void frame_ref_dec(uint32_t phys) {
  if (!phys) return;
  if (kframe_ref_dec((uint64_t)phys) == 0) {
    frame_free_count++;
    if (frame_live > 0) frame_live--;
  }
}

uint32_t frame_refcount(uint32_t phys) {
  return kframe_refcount((uint64_t)phys);
}

void frame_ref_inc64(uint64_t phys) {
  kframe_ref_inc(phys);
}

void frame_ref_dec64(uint64_t phys) {
  if (!phys) return;
  if (kframe_ref_dec(phys) == 0) {
    frame_free_count++;
    if (frame_live > 0) frame_live--;
  }
}

uint32_t frame_refcount64(uint64_t phys) {
  return kframe_refcount(phys);
}


static uint64_t kernel_rsp;
static uint64_t kernel_rbp;
static uint8_t user_stack_array[4096] __attribute__((aligned(16)));

page_t *get_page(uint64_t address, int make, pml4_table_t *pml4) {
  address /= 0x1000;
  uint64_t pml4_idx = (address >> 27) & 0x1FF;
  uint64_t pdpt_idx = (address >> 18) & 0x1FF;
  uint64_t pd_idx = (address >> 9) & 0x1FF;
  uint64_t pt_idx = address & 0x1FF;

  if (!(pml4->pdpt_physical[pml4_idx] & 0x1)) {
    if (!make)
      return 0;
    uint32_t phys;
    page_directory_pointer_t *pdpt;
    if (pml4 != kernel_pml4) {
      phys = frame_alloc();
      if (!phys) return 0;
      pdpt = (page_directory_pointer_t *)page_table_virt(phys);
    } else {
      pdpt = (page_directory_pointer_t *)kmalloc_ap(
          sizeof(page_directory_pointer_t), &phys);
    }
    memset(pdpt, 0, sizeof(page_directory_pointer_t));
    pml4->pdpt_physical[pml4_idx] = phys | 0x7;
  }

  // Use page_table_virt to access physical page table structures safely across all 64-bit RAM
  page_directory_pointer_t *pdpt =
      (page_directory_pointer_t *)page_table_virt(pml4->pdpt_physical[pml4_idx] &
                                              ~0xFFF);

  if (!(pdpt->directories_physical[pdpt_idx] & 0x1)) {
    if (!make)
      return 0;
    uint32_t phys;
    page_directory_t *pd;
    if (pml4 != kernel_pml4) {
      phys = frame_alloc();
      if (!phys) return 0;
      pd = (page_directory_t *)page_table_virt(phys);
    } else {
      pd = (page_directory_t *)kmalloc_ap(sizeof(page_directory_t), &phys);
    }
    memset(pd, 0, sizeof(page_directory_t));
    pdpt->directories_physical[pdpt_idx] = phys | 0x7;
  }

  page_directory_t *pd =
      (page_directory_t *)page_table_virt(pdpt->directories_physical[pdpt_idx] &
                                      ~0xFFF);

  if (!(pd->tables_physical[pd_idx] & 0x1)) {
    if (!make)
      return 0;
    uint32_t phys;
    page_table_t *pt;
    if (pml4 != kernel_pml4) {
      phys = frame_alloc();
      if (!phys) return 0;
      pt = (page_table_t *)page_table_virt(phys);
    } else {
      pt = (page_table_t *)kmalloc_ap(sizeof(page_table_t), &phys);
    }
    memset(pt, 0, sizeof(page_table_t));
    pd->tables_physical[pd_idx] = phys | 0x7;
  } else if (make && pml4 != kernel_pml4 && kernel_pml4) {
    uint64_t k_pml4e = kernel_pml4->pdpt_physical[pml4_idx];
    if (k_pml4e & 0x1) {
      page_directory_pointer_t *k_pdpt =
          (page_directory_pointer_t *)page_table_virt(k_pml4e & ~0xFFFULL);
      uint64_t k_pdpte = k_pdpt->directories_physical[pdpt_idx];
      if (k_pdpte & 0x1) {
        page_directory_t *k_pd =
            (page_directory_t *)page_table_virt(k_pdpte & ~0xFFFULL);
        if ((pd->tables_physical[pd_idx] & ~0xFFFULL) ==
            (k_pd->tables_physical[pd_idx] & ~0xFFFULL)) {
          uint32_t phys = frame_alloc();
          if (!phys) return 0;
          page_table_t *pt = (page_table_t *)page_table_virt(phys);
          page_table_t *k_pt =
              (page_table_t *)page_table_virt(k_pd->tables_physical[pd_idx] & ~0xFFFULL);
          memcpy(pt, k_pt, sizeof(page_table_t));
          pd->tables_physical[pd_idx] = phys | (pd->tables_physical[pd_idx] & 0xFFF);
        }
      }
    }
  }

  page_table_t *pt =
      (page_table_t *)page_table_virt(pd->tables_physical[pd_idx] & ~0xFFF);
  return &pt->pages[pt_idx];
}

void setup_direct_physical_map(pml4_table_t *pml4) {
  print_serial("PAGING: Setting up Direct Physical Map (PAGE_OFFSET = 0x");
  char hx[24];
  k_itoa_hex((uint32_t)(PAGE_OFFSET >> 32), hx);
  print_serial(hx);
  k_itoa_hex((uint32_t)PAGE_OFFSET, hx);
  print_serial(hx);
  print_serial(")...\n");

  uint64_t pml4_idx = (PAGE_OFFSET >> 39) & 0x1FF;

  uint32_t dm_pdpt_phys = 0;
  page_directory_pointer_t *dm_pdpt = (page_directory_pointer_t *)kmalloc_ap(
      sizeof(page_directory_pointer_t), &dm_pdpt_phys);
  if (!dm_pdpt) {
    print_serial("PAGING: ERROR: Failed to allocate Direct Map PDPT!\n");
    return;
  }
  memset(dm_pdpt, 0, sizeof(page_directory_pointer_t));
  pml4->pdpt_physical[pml4_idx] = (uint64_t)dm_pdpt_phys | 0x3ULL; // Present | Writable

  uint64_t map_limit = g_phys_mem_top;
  if (map_limit < 0x100000000ULL) {
    map_limit = 0x100000000ULL; // At least 4GB
  }
  uint64_t num_gb = (map_limit + 0x3FFFFFFFULL) / 0x40000000ULL;
  if (num_gb > 512) num_gb = 512; // 512 GB maximum for single PML4 entry

  print_serial("PAGING: Direct Physical Map covers ");
  char gbs[16];
  k_itoa((int)num_gb, gbs);
  print_serial(gbs);
  print_serial(" GB physical memory (2MB pages)\n");

  for (uint64_t gb = 0; gb < num_gb; gb++) {
    uint32_t dm_pd_phys = 0;
    page_directory_t *dm_pd = (page_directory_t *)kmalloc_ap(
        sizeof(page_directory_t), &dm_pd_phys);
    if (!dm_pd) {
      print_serial("PAGING: ERROR: Failed to allocate Direct Map PD for GB\n");
      break;
    }
    memset(dm_pd, 0, sizeof(page_directory_t));

    for (uint64_t entry = 0; entry < 512; entry++) {
      uint64_t phys_addr = (gb * 0x40000000ULL) + (entry * 0x200000ULL);
      // Present (0x1) | Writable (0x2) | Page Size 2MB (0x80)
      dm_pd->tables_physical[entry] = phys_addr | 0x83ULL;
    }

    dm_pdpt->directories_physical[gb] = (uint64_t)dm_pd_phys | 0x3ULL;
  }
  print_serial("PAGING: Direct Physical Map setup complete.\n");
}

static inline void paging_apply_page_cache_mode(page_t *p,
                                                paging_cache_mode_t mode) {
  if (!p) return;
  switch (mode) {
  case PAGING_CACHE_WC:
    p->pwt = 1;
    p->pcd = 0;
    p->pat = 0; // PA1 = WC
    break;
  case PAGING_CACHE_UC_MINUS:
    p->pwt = 0;
    p->pcd = 1;
    p->pat = 0; // PA2 = UC-
    break;
  case PAGING_CACHE_UC:
    p->pwt = 1;
    p->pcd = 1;
    p->pat = 0; // PA3 = UC
    break;
  case PAGING_CACHE_WB:
  default:
    p->pwt = 0;
    p->pcd = 0;
    p->pat = 0; // PA0 = WB
    break;
  }
}

static void paging_mark_direct_map_cache(pml4_table_t *pml4, uint64_t phys_addr,
                                         uint64_t size,
                                         paging_cache_mode_t mode) {
  if (!pml4 || size == 0) return;

  uint64_t dm_pml4_idx = (PAGE_OFFSET >> 39) & 0x1FF;
  uint64_t dm_pml4e = pml4->pdpt_physical[dm_pml4_idx];
  if (!(dm_pml4e & 0x1)) return;

  page_directory_pointer_t *dm_pdpt =
      (page_directory_pointer_t *)page_table_virt(dm_pml4e & ~0xFFFULL);
  uint64_t end_addr = phys_addr + size;
  if (end_addr < phys_addr) return;

  uint64_t cache_bits = 0;
  if (mode == PAGING_CACHE_WC)
    cache_bits = (1ULL << 3); // PWT=1, PCD=0, PAT(bit12)=0 -> PA1(WC)
  else if (mode == PAGING_CACHE_UC_MINUS)
    cache_bits = (1ULL << 4); // PA2(UC-)
  else if (mode == PAGING_CACHE_UC)
    cache_bits = (1ULL << 3) | (1ULL << 4); // PA3(UC)

  // Only update 2MB direct-map entries wholly inside [phys_addr, end_addr)
  // so adjacent System RAM in a partial 2MB block is never demoted from WB.
  uint64_t start_2m = (phys_addr + 0x1FFFFFULL) & ~0x1FFFFFULL;
  uint64_t end_2m = end_addr & ~0x1FFFFFULL;
  for (uint64_t pa = start_2m; pa < end_2m; pa += 0x200000ULL) {
    uint64_t gb = (pa >> 30) & 0x1FF;
    uint64_t pd_idx = (pa >> 21) & 0x1FF;
    uint64_t pdpte = dm_pdpt->directories_physical[gb];
    if (!(pdpte & 0x1)) continue;
    page_directory_t *dm_pd =
        (page_directory_t *)page_table_virt(pdpte & ~0xFFFULL);
    uint64_t pde = dm_pd->tables_physical[pd_idx];
    if ((pde & 0x81ULL) == 0x81ULL) {
      dm_pd->tables_physical[pd_idx] = (pde & ~((1ULL << 3) | (1ULL << 4) | (1ULL << 12))) | cache_bits;
    }
  }
}

uint64_t paging_read_pat_msr(void) {
  uint32_t lo = 0, hi = 0;
  __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x277));
  return ((uint64_t)hi << 32) | lo;
}

int paging_init_pat_cpu(void) {
  // Ensure IA32_EFER.NXE (bit 11) is enabled on every CPU (BSP + all APs)
  // before accessing any NX-protected WC VRAM or user-space pages.
  uint32_t ext_max = 0, ext_ebx = 0, ext_ecx = 0, ext_edx = 0;
  __asm__ volatile("cpuid"
                   : "=a"(ext_max), "=b"(ext_ebx), "=c"(ext_ecx), "=d"(ext_edx)
                   : "a"(0x80000000U));
  if (ext_max >= 0x80000001U) {
    uint32_t eax1, ebx1, ecx1, edx1;
    __asm__ volatile("cpuid"
                     : "=a"(eax1), "=b"(ebx1), "=c"(ecx1), "=d"(edx1)
                     : "a"(0x80000001U));
    if (edx1 & (1U << 20)) {
      uint32_t efer_lo, efer_hi;
      __asm__ volatile("rdmsr" : "=a"(efer_lo), "=d"(efer_hi) : "c"(0xC0000080));
      efer_lo |= (1U << 11); // EFER.NXE
      __asm__ volatile("wrmsr" : : "a"(efer_lo), "d"(efer_hi), "c"(0xC0000080));
    }
  }

  // Configure IA32_PAT MSR (0x277) consistently across BSP and all APs:
  // PA0=WB(06), PA1=WC(01), PA2=UC-(07), PA3=UC(00),
  // PA4=WB(06), PA5=WC(01), PA6=UC-(07), PA7=UC(00).
  uint32_t cpuid_eax, cpuid_ebx, cpuid_ecx, cpuid_edx;
  __asm__ volatile("cpuid"
                   : "=a"(cpuid_eax), "=b"(cpuid_ebx), "=c"(cpuid_ecx),
                     "=d"(cpuid_edx)
                   : "a"(1), "c"(0));
  if (!(cpuid_edx & (1U << 16))) {
    return 0;
  }
  uint32_t pat_lo = 0x00070106;
  uint32_t pat_hi = 0x00070106;
  __asm__ volatile("wrmsr" : : "a"(pat_lo), "d"(pat_hi), "c"(0x277));
  flush_tlb_global();
  return 1;
}

void paging_init() {
  print_serial("PAGING FIX V2: Initializing 4-level paging...\n");

  // Probe CPUID extended capabilities (NX bit and physical address width, imitate Linux setup.c)
  uint32_t ext_max = 0, ext_eax = 0, ext_ebx = 0, ext_ecx = 0, ext_edx = 0;
  __asm__ volatile("cpuid" : "=a"(ext_max), "=b"(ext_ebx), "=c"(ext_ecx), "=d"(ext_edx) : "a"(0x80000000U));

  if (ext_max >= 0x80000001U) {
    __asm__ volatile("cpuid" : "=a"(ext_eax), "=b"(ext_ebx), "=c"(ext_ecx), "=d"(ext_edx) : "a"(0x80000001U));
    if (ext_edx & (1U << 20)) { // CPUID.80000001H:EDX.NX [bit 20]
      uint32_t efer_lo, efer_hi;
      __asm__ volatile("rdmsr" : "=a"(efer_lo), "=d"(efer_hi) : "c"(0xC0000080));
      efer_lo |= (1 << 11); // Set NXE bit
      __asm__ volatile("wrmsr" : : "a"(efer_lo), "d"(efer_hi), "c"(0xC0000080));
      print_serial("PAGING: NX bit enabled via EFER\n");
    } else {
      print_serial("PAGING: NX not supported by CPU\n");
    }
  }

  if (ext_max >= 0x80000008U) {
    __asm__ volatile("cpuid" : "=a"(ext_eax), "=b"(ext_ebx), "=c"(ext_ecx), "=d"(ext_edx) : "a"(0x80000008U));
    uint32_t phys_bits = ext_eax & 0xFF;
    char pbuf[16];
    k_itoa((int)phys_bits, pbuf);
    print_serial("PAGING: CPU phys_bits = ");
    print_serial(pbuf);
    print_serial("\n");
  }

  // Configure IA32_PAT MSR (0x277) on BSP (APs call paging_init_pat_cpu() in smp.c)
  if (paging_init_pat_cpu()) {
    print_serial("PAGING: IA32_PAT configured (PA1=WC for fast PCIe burst writes)\n");
  }

  uint64_t lfb_phys = 0;
  uint64_t lfb_map_bytes = 0x8000000ULL;
  boot_info_t *info = get_boot_info();
  if (info->magic == BOOT_INFO_MAGIC) {
    lfb_phys = ((uint64_t)info->fb_addr_hi << 32) | info->fb_addr_lo;
    if (lfb_phys != 0 && lfb_phys != 0xFFFFFFFF && info->fb_width > 0 && info->fb_height > 0) {
      uint64_t pitch_bytes = info->fb_pitch ? (uint64_t)info->fb_pitch : ((uint64_t)info->fb_width * 4ULL);
      lfb_map_bytes = (pitch_bytes * (uint64_t)info->fb_height + 0xFFFFFULL) & ~0xFFFFFULL;
      if (lfb_map_bytes < 0x1000000ULL) lfb_map_bytes = 0x1000000ULL; // >= 16MB
      if (lfb_map_bytes > 0x8000000ULL) lfb_map_bytes = 0x8000000ULL; // <= 128MB
    }
  }

  uint32_t phys_pml4;
  kernel_pml4 = (pml4_table_t *)kmalloc_ap(sizeof(pml4_table_t), &phys_pml4);
  memset(kernel_pml4, 0, sizeof(pml4_table_t));
  kernel_pml4_phys = phys_pml4;

  print_serial("PAGING: Identity mapping first 3GB...\n");
  for (uint64_t i = 0; i < 0xC0000000ULL; i += 0x1000) {
    if ((i % 0x2000000) == 0) { // Every 32MB
      print_serial(".");
    }
    page_t *page = get_page(i, 1, kernel_pml4);
    if (i == 0) {
      // Leave Page 0 (0x00000000 - 0x00000FFF) UNMAPPED!
      // This protects the IVT, BDA, and low memory from being accidentally
      // overwritten by NULL pointer dereferences or driver bugs,
      // which causes laptop CPU machine checks, SMM panics, and triple faults!
      page->present = 0;
      page->rw = 0;
      page->user = 0;
      page->frame = 0;
      continue;
    }
    page->present = 1;
    page->rw = 1;
    page->user = 0;
    if (lfb_phys != 0 && lfb_phys != 0xFFFFFFFF &&
        i >= lfb_phys && i < lfb_phys + lfb_map_bytes) {
      paging_apply_page_cache_mode(page, PAGING_CACHE_WC);
    }
    page->frame = i >> 12;
  }
  print_serial(" Done.\n");

  // Determine the kernel's actual physical base from the current page tables.
  // The UEFI bootloader maps 0xC0000000 → (kernelAddr - 0x100000) using 2MB
  // pages in pd_high.  If the kernel was loaded at a physical address other
  // than 0x100000, hardcoding physical 0 here would break everything after
  // the CR3 switch below.
  uint64_t kernel_phys_base = 0; // safe default: 0xC0000000 → physical 0
  {
    uint64_t old_cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(old_cr3));
    uint64_t *old_pml4 = (uint64_t *)(uintptr_t)(old_cr3 & ~0xFFFULL);
    if (old_pml4[0] & 1) {
      uint64_t *old_pdpt = (uint64_t *)(uintptr_t)(old_pml4[0] & ~0xFFFULL);
      if (old_pdpt[3] & 1) {
        uint64_t *old_pd = (uint64_t *)(uintptr_t)(old_pdpt[3] & ~0xFFFULL);
        if (old_pd[0] & 0x80) { // 2MB huge page (PS bit set)
          kernel_phys_base = old_pd[0] & 0xFFFFFFFFF00000ULL;
          print_serial("PAGING: Bootloader kernel phys base = 0x");
          char hxb[24];
          k_itoa_hex((uint32_t)kernel_phys_base, hxb);
          print_serial(hxb);
          print_serial("\n");
        }
      }
    }
  }

  print_serial("PAGING: Mapping kernel to 0xC0000000 (256MB)...\n");
  for (uint64_t i = 0; i < 0x10000000; i += 0x1000) {
    page_t *page = get_page(0xC0000000 + i, 1, kernel_pml4);
    page->present = 1;
    page->rw = 1;
    page->user = 0;
    page->frame = (kernel_phys_base + i) >> 12;
  }
  {
    char hx[24];
    uint64_t pml4v = (uint64_t)kernel_pml4;
    uint64_t *pml4e = (uint64_t *)(uintptr_t)pml4v;
    uint64_t pdpt_phys = pml4e[0] & ~0xFFFULL;
    uint64_t *pdpte = (uint64_t *)(uintptr_t)pdpt_phys;
    uint64_t pd_phys = pdpte[3] & ~0xFFFULL;
    uint64_t *pde = (uint64_t *)(uintptr_t)pd_phys;
    uint64_t pt_phys = pde[0] & ~0xFFFULL;
    uint64_t *pte = (uint64_t *)(uintptr_t)pt_phys;
    print_serial("[DBG-A] pml4[0]="); k_itoa_hex((uint32_t)pml4e[0], hx); print_serial(hx);
    print_serial(" pdpt[3]="); k_itoa_hex((uint32_t)pdpte[3], hx); print_serial(hx);
    print_serial(" pd[0]="); k_itoa_hex((uint32_t)pde[0], hx); print_serial(hx);
    print_serial(" pt[0]="); k_itoa_hex((uint32_t)pte[0], hx); print_serial(hx);
    print_serial(" pt[0x100]="); k_itoa_hex((uint32_t)pte[0x100], hx); print_serial(hx);
    print_serial(" pt[0x158]="); k_itoa_hex((uint32_t)pte[0x158], hx); print_serial(hx);
    print_serial("\n");
  }

  print_serial("PAGING: Mapping APIC/MMIO (0xF0000000+) as UC...\n");
  for (uint64_t i = 0xF0000000; i < 0x100000000ULL; i += 0x1000) {
    page_t *page = get_page(i, 1, kernel_pml4);
    page->present = 1;
    page->rw = 1;
    page->user = 0;
    paging_apply_page_cache_mode(page, PAGING_CACHE_UC);
    page->frame = i >> 12;
  }

  // Map the framebuffer reported by the bootloader (BIOS VESA / UEFI GOP).
  // (lfb_phys was already resolved above from boot_info_t at 0x6000.)
  if (lfb_phys != 0 && lfb_phys != 0xFFFFFFFF) {
    print_serial("PAGING: Mapping Bootloader LFB (0x");
    char hex[24];
    if ((uint32_t)(lfb_phys >> 32) != 0) {
      k_itoa_hex((uint32_t)(lfb_phys >> 32), hex);
      print_serial(hex);
      print_serial(":");
    }
    k_itoa_hex((uint32_t)lfb_phys, hex);
    print_serial(hex);
    print_serial(")...\n");
    // Identity-style alias of the framebuffer. If the framebuffer physical
    // address lands inside the kernel's higher-half virtual region
    // (0xC0000000-0xC8000000) this would clobber the kernel's own code
    // mapping, so skip it there - the 0xE0000000 mirror below still works.
    if (lfb_phys < 0xC0000000ULL || lfb_phys >= 0xC8000000ULL) {
      for (uint64_t i = 0; i < lfb_map_bytes; i += 0x1000) {
        page_t *page = get_page(lfb_phys + i, 1, kernel_pml4);
        page->present = 1;
        page->rw = 1;
        page->user = 0;
        page->pwt = 1; // Selects PA1 (Write-Combining)
        page->pcd = 0;
        page->pat = 0;
        page->frame = (lfb_phys + i) >> 12;
      }
    }
    // Mirror the framebuffer into the 0xE0000000 window the bootloader uses,
    // so code that renders through the virtual window keeps working.
    for (uint64_t i = 0; i < lfb_map_bytes; i += 0x1000) {
      page_t *page = get_page(0xE0000000 + i, 1, kernel_pml4);
      page->present = 1;
      page->rw = 1;
      page->user = 0;
      page->pwt = 1; // Selects PA1 (Write-Combining)
      page->pcd = 0;
      page->pat = 0;
      page->frame = (lfb_phys + i) >> 12;
    }
  }

  // 2. Map default VBOX/QEMU LFB range (0xE0000000) just in case.
  // Only when no real framebuffer was reported - otherwise the 0xE0000000
  // window above must keep pointing at the actual framebuffer (lfb_phys).
  if (lfb_phys == 0 || lfb_phys == 0xFFFFFFFF) {
    print_serial("PAGING: Mapping Default High VRAM Range (128MB)...\n");
    for (uint64_t i = 0; i < 0x8000000; i += 0x1000) { // Map 128MB
      page_t *page = get_page(0xE0000000 + i, 1, kernel_pml4);
      page->present = 1;
      page->rw = 1;
      page->user = 0;
      page->pwt = 1; // Selects PA1 (Write-Combining)
      page->pcd = 0;
      page->pat = 0;
      page->frame = (0xE0000000 + i) >> 12;
    }
  }

  // Enable SMEP & SMAP only if the CPU supports them (CPUID.7:EBX).
  // Setting unsupported CR4 bits causes #GP on real hardware.
  {
    uint32_t eax7, ebx7, ecx7, edx7;
    __asm__ volatile("cpuid" : "=a"(eax7), "=b"(ebx7), "=c"(ecx7), "=d"(edx7)
                     : "a"(7), "c"(0));
    uint64_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    if (ebx7 & (1 << 7))  { cr4 |= (1 << 20); print_serial("SMEP enabled.\n"); }
    if (ebx7 & (1 << 20)) { cr4 |= (1 << 21); smap_enabled = 1; print_serial("SMAP enabled.\n"); }
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4));
  }

  // Setup Direct Physical Map before loading CR3
  setup_direct_physical_map(kernel_pml4);

  // Pre-allocate top-level PDPT for MMIO_WC_OFFSET (PML4[274]) so all future
  // user address spaces share the same WC MMIO mappings automatically.
  {
    uint64_t wc_pml4_idx = (MMIO_WC_OFFSET >> 39) & 0x1FF;
    uint32_t wc_pdpt_phys = 0;
    page_directory_pointer_t *wc_pdpt =
        (page_directory_pointer_t *)kmalloc_ap(sizeof(page_directory_pointer_t), &wc_pdpt_phys);
    if (wc_pdpt) {
      memset(wc_pdpt, 0, sizeof(page_directory_pointer_t));
      kernel_pml4->pdpt_physical[wc_pml4_idx] = (uint64_t)wc_pdpt_phys | 0x3ULL;
    }
  }

  // Prevent WB vs WC aliasing across PAGE_OFFSET direct map for the bootloader LFB
  if (lfb_phys != 0 && lfb_phys != 0xFFFFFFFF) {
    paging_mark_direct_map_cache(kernel_pml4, lfb_phys, lfb_map_bytes,
                                 PAGING_CACHE_WC);
  }

  set_current_pml4((uint64_t)kernel_pml4);

  {
    char hx[24];
    uint64_t pml4v = (uint64_t)kernel_pml4;
    uint64_t *pml4e = (uint64_t *)(uintptr_t)pml4v;
    uint64_t pdpt_phys = pml4e[0] & ~0xFFFULL;
    uint64_t *pdpte = (uint64_t *)(uintptr_t)pdpt_phys;
    uint64_t pd_phys = pdpte[3] & ~0xFFFULL;
    uint64_t *pde = (uint64_t *)(uintptr_t)pd_phys;
    uint64_t pt_phys = pde[0] & ~0xFFFULL;
    uint64_t *pte = (uint64_t *)(uintptr_t)pt_phys;
    print_serial("[PAGING DBG] pml4v="); k_itoa_hex((uint32_t)pml4v, hx); print_serial(hx);
    print_serial(" phys="); k_itoa_hex((uint32_t)phys_pml4, hx); print_serial(hx);
    print_serial("\n[PAGING DBG] pml4[0]="); k_itoa_hex((uint32_t)pml4e[0], hx); print_serial(hx);
    print_serial(" pdpt[3]="); k_itoa_hex((uint32_t)pdpte[3], hx); print_serial(hx);
    print_serial("\n[PAGING DBG] pd[0]="); k_itoa_hex((uint32_t)pde[0], hx); print_serial(hx);
    print_serial(" pt[0x158]="); k_itoa_hex((uint32_t)pte[0x158], hx); print_serial(hx);
    print_serial("\n[PAGING DBG] pt[0x8d]="); k_itoa_hex((uint32_t)pte[0x8d], hx); print_serial(hx);
    print_serial("\n");
  }

  __asm__ volatile("mov %0, %%cr3" : : "r"((uint64_t)phys_pml4));
  flush_tlb_global();
  print_serial("[POST-CR3] PAGING ENABLED (Global TLB flushed)\n");

  // Smoke test direct physical map access to kernel code at 1MB
  volatile uint32_t *dm_check = (volatile uint32_t *)phys_to_virt(0x100000ULL);
  uint32_t dm_val = *dm_check;
  (void)dm_val;
  print_serial("PAGING: Direct Physical Map verified active at PAGE_OFFSET\n");
}

void switch_page_directory(pml4_table_t *new_dir) {
  if (!new_dir) return;

  uint64_t phys;
  if ((uintptr_t)new_dir >= PAGE_OFFSET) {
    phys = virt_to_phys(new_dir);
  } else if ((uintptr_t)new_dir >= 0xC0000000ULL) {
    phys = (uint64_t)(uintptr_t)new_dir - 0xC0000000ULL;
  } else {
    phys = (uint64_t)(uintptr_t)new_dir;
  }

  uint64_t cur_cr3;
  __asm__ volatile("mov %%cr3, %0" : "=r"(cur_cr3));
  if (phys == (cur_cr3 & ~0xFFFULL)) {
    return;
  }

  set_current_pml4(phys);
  __asm__ volatile("mov %0, %%cr3" : : "r"(phys) : "memory");
  tlb_context_switch_flush_count++;
}

static spinlock_irq_t cow_lock = {{0}, 0};

pml4_table_t *copy_page_directory(pml4_table_t *src) {
  if (!src)
    return 0;

  pml4_table_t *new_pml4 = paging_create_user_address_space();
  if (!new_pml4)
    return 0;

  cow_fork_count++;
  int demoted_cow = 0;

  // Sparse walk over populated user page tables (< 0xC0000000)
  for (uint64_t pml4_idx = 0; pml4_idx < 256; pml4_idx++) {
    uint64_t pml4e = src->pdpt_physical[pml4_idx];
    if (!(pml4e & 0x1))
      continue;

    page_directory_pointer_t *pdpt =
        (page_directory_pointer_t *)page_table_virt(pml4e & ~0xFFFULL);
    for (uint64_t pdpt_idx = 0; pdpt_idx < 512; pdpt_idx++) {
      uint64_t pdpte = pdpt->directories_physical[pdpt_idx];
      if (!(pdpte & 0x1) || (pdpte & 0x80))
        continue;

      page_directory_t *pd =
          (page_directory_t *)page_table_virt(pdpte & ~0xFFFULL);
      for (uint64_t pd_idx = 0; pd_idx < 512; pd_idx++) {
        uint64_t pde = pd->tables_physical[pd_idx];
        if (!(pde & 0x1) || (pde & 0x80))
          continue;

        uint64_t base_va = (pml4_idx << 39) | (pdpt_idx << 30) | (pd_idx << 21);
        if (base_va >= 0xC0000000ULL)
          break;

        page_table_t *pt = (page_table_t *)page_table_virt(pde & ~0xFFFULL);
        for (uint64_t pt_idx = 0; pt_idx < 512; pt_idx++) {
          uint64_t addr = base_va | (pt_idx << 12);
          if (addr >= 0xC0000000ULL)
            break;

          page_t *src_page = &pt->pages[pt_idx];
          if (src_page->present && (src_page->user || src_page->prot_none)) {
            page_t *dst_page = get_page(addr, 1, new_pml4);
            if (!dst_page) {
              paging_free_address_space(new_pml4);
              return 0;
            }

            uint64_t phys = ((uint64_t)src_page->frame) << 12;
            if (src_page->shared) {
              // MAP_SHARED mapping: keep writability across fork() without CoW splitting
              dst_page->present = 1;
              dst_page->rw = src_page->rw;
              dst_page->user = src_page->user;
              dst_page->prot_none = src_page->prot_none;
              dst_page->cow = 0;
              dst_page->shared = 1;
              dst_page->frame = src_page->frame;
              dst_page->nx = src_page->nx;
              src_page->cow = 0;

              frame_ref_inc64(phys);
            } else if (src_page->rw || src_page->cow) {
              src_page->rw = 0;
              src_page->cow = 1;
              demoted_cow = 1;

              dst_page->present = 1;
              dst_page->rw = 0;
              dst_page->user = src_page->user;
              dst_page->prot_none = src_page->prot_none;
              dst_page->cow = 1;
              dst_page->frame = src_page->frame;
              dst_page->nx = src_page->nx;

              frame_ref_inc64(phys);
              cow_shared_pages++;
            } else {
              dst_page->present = 1;
              dst_page->rw = 0;
              dst_page->user = src_page->user;
              dst_page->prot_none = src_page->prot_none;
              dst_page->cow = 0;
              dst_page->frame = src_page->frame;
              dst_page->nx = src_page->nx;

              frame_ref_inc64(phys);
            }
          }
        }
      }
    }
  }

  if (demoted_cow) {
    uint64_t src_cr3 = virt_to_phys((uint64_t)src);
    smp_tlb_shootdown(src_cr3, 0, 0xC0000000ULL);
  } else {
    flush_tlb_local();
  }
  return new_pml4;
}

int cow_break_page(pml4_table_t *pml4, uint64_t va) {
  if (!pml4 || va >= 0xC0000000ULL)
    return 0;

  uint64_t page_va = va & ~0xFFFULL;
  spinlock_irq_acquire(&cow_lock);

  page_t *p = get_page(page_va, 0, pml4);
  if (!p || !p->present || !p->user || !p->cow || p->rw) {
    spinlock_irq_release(&cow_lock);
    return 0;
  }

  uint64_t old_phys = ((uint64_t)p->frame) << 12;

  // Sole-owner fast path: reuse frame in-place without allocating or copying
  if (frame_refcount64(old_phys) <= 1) {
    p->rw = 1;
    p->cow = 0;
    spinlock_irq_release(&cow_lock);

    uint64_t target_cr3 = virt_to_phys((uint64_t)pml4);
    smp_tlb_shootdown(target_cr3, page_va, 0x1000);
    cow_break_count++;
    return 1;
  }

  uint64_t new_phys = frame_alloc64();
  if (!new_phys) {
    spinlock_irq_release(&cow_lock);
    return 0; // OOM
  }
  void *new_buf = page_table_virt(new_phys);
  void *old_buf = page_table_virt(old_phys);

  memcpy(new_buf, old_buf, 4096);

  p->frame = new_phys >> 12;
  p->rw = 1;
  p->cow = 0;

  spinlock_irq_release(&cow_lock);

  frame_ref_dec64(old_phys);

  uint64_t target_cr3 = virt_to_phys((uint64_t)pml4);
  smp_tlb_shootdown(target_cr3, page_va, 0x1000);
  cow_break_count++;
  return 1;
}

pml4_table_t *paging_create_user_address_space() {
  uint32_t phys = frame_alloc();
  if (!phys)
    return 0;
  pml4_table_t *pml4 = (pml4_table_t *)page_table_virt(phys);
  memset(pml4, 0, sizeof(pml4_table_t));

  // We must DEEP COPY the PDPTs because otherwise user mappings corrupt the kernel globally.
  // The kernel identity maps 0-1GB, and high memory. 
  // All these are inside kernel_pml4->pdpt_physical[0]
  uint32_t pdpt0_phys = frame_alloc();
  if (!pdpt0_phys) {
    frame_free(phys);
    return 0;
  }
  page_directory_pointer_t *pdpt0 = (page_directory_pointer_t *)page_table_virt(pdpt0_phys);
  memset(pdpt0, 0, sizeof(page_directory_pointer_t));
  
  page_directory_pointer_t *kernel_pdpt0 = (page_directory_pointer_t *)page_table_virt(kernel_pml4->pdpt_physical[0] & ~0xFFF);
  
  for (int i = 0; i < 512; i++) {
    if (kernel_pdpt0->directories_physical[i] & 0x1) {
      uint32_t pd_phys = frame_alloc();
      if (!pd_phys)
        break;
      page_directory_t *pd = (page_directory_t *)page_table_virt(pd_phys);
      
      page_directory_t *kernel_pd = (page_directory_t *)page_table_virt(kernel_pdpt0->directories_physical[i] & ~0xFFF);
      memcpy(pd, kernel_pd, sizeof(page_directory_t));
      
      pdpt0->directories_physical[i] = pd_phys | 0x7;
    }
  }

  pml4->pdpt_physical[0] = pdpt0_phys | 0x7;

  // Direct physical map sharing (PAGE_OFFSET = 0xFFFF888000000000) & WC MMIO sharing (MMIO_WC_OFFSET)
  uint64_t dm_pml4_idx = (PAGE_OFFSET >> 39) & 0x1FF;
  pml4->pdpt_physical[dm_pml4_idx] = kernel_pml4->pdpt_physical[dm_pml4_idx];
  uint64_t wc_pml4_idx = (MMIO_WC_OFFSET >> 39) & 0x1FF;
  pml4->pdpt_physical[wc_pml4_idx] = kernel_pml4->pdpt_physical[wc_pml4_idx];

  return pml4;
}

void paging_map_user_page(pml4_table_t *pml4, uint64_t virtual_addr,
                          uint64_t physical_addr, int flags) {
  page_t *p = get_page(virtual_addr, 1, pml4);
  p->present = 1;

  int want_rw = (flags & 0x2) ? 1 : 0;
  int want_x = (flags & 0x4) ? 1 : 0;
  int want_shared = (flags & PAGING_FLAG_SHARED) ? 1 : 0;

  p->rw = want_rw;
  p->nx = want_x ? 0 : 1;
  p->shared = want_shared;
  p->prot_none = 0;
  p->cow = 0;

  p->user = 1;
  p->frame = physical_addr >> 12;

  invlpg(virtual_addr);
  tlb_invlpg_count++;
}

void paging_update_user_page_perms(pml4_table_t *pml4, uint64_t virtual_addr, int flags) {
  page_t *p = get_page(virtual_addr, 0, pml4);
  if (!p || !p->present || (!p->user && !p->prot_none)) return;

  int want_rw = (flags & 0x2) ? 1 : 0;
  int want_x = (flags & 0x4) ? 1 : 0;
  int want_user = (flags & 0x7) ? 1 : 0; // PROT_NONE (0) blocks Ring-3 reads/writes/exec

  p->rw = want_rw;
  p->nx = want_x ? 0 : 1;
  p->user = want_user;
  p->prot_none = want_user ? 0 : 1;

  uint64_t target_cr3 = pml4 ? virt_to_phys((uint64_t)pml4) : 0;
  smp_tlb_shootdown(target_cr3, virtual_addr, 0x1000);
}

void paging_unmap_user_page(pml4_table_t *pml4, uint64_t virtual_addr) {
  page_t *p = get_page(virtual_addr, 0, pml4);
  if (!p || !p->present || (!p->user && !p->prot_none)) return;

  uint64_t frame_phys = ((uint64_t)p->frame) << 12;
  p->present = 0;
  p->rw = 0;
  p->user = 0;
  p->prot_none = 0;
  p->shared = 0;
  p->cow = 0;
  p->frame = 0;

  uint64_t target_cr3 = pml4 ? virt_to_phys((uint64_t)pml4) : 0;
  smp_tlb_shootdown(target_cr3, virtual_addr, 0x1000);

  frame_ref_dec64(frame_phys);
}

void enter_user_mode(void *entry_point) {
  if (get_in_user_mode())
    return;
  set_in_user_mode(1);

  __asm__ volatile("mov %%rsp, %0" : "=r"(kernel_rsp));
  __asm__ volatile("mov %%rbp, %0" : "=r"(kernel_rbp));

  uint64_t user_stack = (uint64_t)user_stack_array + 4096;

  __asm__ volatile("cli\n"
                   "mov $0x23, %%ax\n"
                   "mov %%ax, %%ds\n"
                   "mov %%ax, %%es\n"
                   "mov %%ax, %%fs\n"
                   "mov %%ax, %%gs\n"
                   "push $0x23\n"
                   "push %0\n"
                   "push $0x202\n"
                   "push $0x1B\n"
                   "push %1\n"
                   "iretq\n"
                   :
                   : "r"(user_stack), "r"((uint64_t)entry_point)
                   : "ax", "memory");
  set_in_user_mode(0);
}

void return_to_kernel() {
  if (!get_in_user_mode())
    return;
  set_in_user_mode(0);

  __asm__ volatile("cli\n"
                   "mov $0x10, %%ax\n"
                   "mov %%ax, %%ds\n"
                   "mov %%ax, %%es\n"
                   "mov %%ax, %%fs\n"
                   "mov %%ax, %%gs\n"
                   "mov %0, %%rsp\n"
                   "mov %1, %%rbp\n"
                   "sti\n"
                   "ret\n"
                   :
                   : "r"(kernel_rsp), "r"(kernel_rbp)
                   : "ax", "memory");
}

uint64_t page_fault_handler(registers_t *regs) {
  if (regs->err_code & 0x8) {
    return 0; // Reserved-bit violation in page tables
  }

  uint64_t fault_addr;
  __asm__ volatile("mov %%cr2, %0" : "=r"(fault_addr));

  task_t *cur = get_current_task();
  pml4_table_t *pml4 = cur && cur->pagedir ? cur->pagedir : (pml4_table_t *)page_table_virt(get_current_pml4() & ~0xFFFULL);

  // 1. COW first (user-range write faults only: bit 1 of err_code is set)
  if ((regs->err_code & 0x2) && fault_addr < 0xC0000000ULL && pml4) {
    if (cow_break_page(pml4, fault_addr)) {
      return (uint64_t)regs; // Handled: retries the faulting write instruction
    }
  }

  // 2. Demand paging second (any fault kind)
  if (cur) {
    demand_fault_count++;
    if (vm_demand_fault_resolve(cur, fault_addr)) {
      return (uint64_t)regs; // Handled: retries the faulting instruction
    }
  }

  return 0; // Not a COW fault or demand paging fault; falls through to crash handling
}

void paging_free_address_space(pml4_table_t *pml4) {
  if (!pml4)
    return;

  for (int pml4_idx = 0; pml4_idx < 512; pml4_idx++) {
    if (pml4_idx >= 256) {
      continue; // Skip kernel higher-half mappings (including Direct Physical Map)
    }

    uint64_t pdpte_raw = pml4->pdpt_physical[pml4_idx];
    if (!(pdpte_raw & 0x1))
      continue;

    uint64_t pdpt_phys = pdpte_raw & ~0xFFFULL;
    page_directory_pointer_t *pdpt =
        (page_directory_pointer_t *)page_table_virt(pdpt_phys);

    for (int pdpt_idx = 0; pdpt_idx < 512; pdpt_idx++) {
      uint64_t pde_raw = pdpt->directories_physical[pdpt_idx];
      if (!(pde_raw & 0x1) || (pde_raw & 0x80))
        continue;

      uint64_t pd_phys = pde_raw & ~0xFFFULL;
      page_directory_t *pd =
          (page_directory_t *)page_table_virt(pd_phys);

      for (int pd_idx = 0; pd_idx < 512; pd_idx++) {
        uint64_t pte_raw = pd->tables_physical[pd_idx];
        if (!(pte_raw & 0x1) || (pte_raw & 0x80))
          continue;

        uint64_t pt_phys = pte_raw & ~0xFFFULL;
        if (frame_in_region(pt_phys)) {
          // Owned user page table!
          page_table_t *pt = (page_table_t *)page_table_virt(pt_phys);
          for (int pt_idx = 0; pt_idx < 512; pt_idx++) {
            page_t *p = &pt->pages[pt_idx];
            if (p->present && (p->user || p->prot_none)) {
              uint64_t frame_phys = ((uint64_t)p->frame) << 12;
              frame_ref_dec64(frame_phys);
            }
          }
          frame_free64(pt_phys);
        }
      }

      if (frame_in_region(pd_phys)) {
        frame_free64(pd_phys);
      }
    }

    if (frame_in_region(pdpt_phys)) {
      frame_free64(pdpt_phys);
    }
  }

  uint64_t pml4_phys = ((uintptr_t)pml4 >= PAGE_OFFSET) ? virt_to_phys((uint64_t)(uintptr_t)pml4) : (uint64_t)(uintptr_t)pml4;
  if (frame_in_region(pml4_phys)) {
    frame_free64(pml4_phys);
  }
  as_teardown_count++;
}

static uint64_t next_mmio_virt = 0xD0000000ULL;
static uint64_t next_wc_virt = MMIO_WC_OFFSET;
static spinlock_irq_t mmio_lock = {{0}, 0};

#define MAX_WC_CACHE_ENTRIES 16
typedef struct {
  uint64_t phys_aligned;
  uint64_t total_size;
  uint64_t virt_start;
} wc_cache_entry_t;
static wc_cache_entry_t wc_cache[MAX_WC_CACHE_ENTRIES];
static int wc_cache_count = 0;

static void *paging_map_mmio_internal(uint64_t physical_addr, uint64_t size,
                                      paging_cache_mode_t mode,
                                      int use_wc_arena) {
  if (size == 0) return 0;
  if (!kernel_pml4) return (void *)(uintptr_t)physical_addr;

  uint64_t page_offset = physical_addr & 0xFFFULL;
  uint64_t phys_aligned = physical_addr & ~0xFFFULL;
  uint64_t total_size = (page_offset + size + 0xFFFULL) & ~0xFFFULL;

  spinlock_irq_acquire(&mmio_lock);
  if (use_wc_arena) {
    for (int i = 0; i < wc_cache_count; i++) {
      if (wc_cache[i].phys_aligned <= phys_aligned &&
          wc_cache[i].phys_aligned + wc_cache[i].total_size >=
              phys_aligned + total_size) {
        uint64_t hit_va = wc_cache[i].virt_start +
                          (phys_aligned - wc_cache[i].phys_aligned) + page_offset;
        spinlock_irq_release(&mmio_lock);
        return (void *)(uintptr_t)hit_va;
      }
    }
  }

  uint64_t virt_start;
  if (use_wc_arena) {
    virt_start = next_wc_virt;
    if (virt_start + total_size >= MMIO_WC_OFFSET + 0x8000000000ULL) {
      spinlock_irq_release(&mmio_lock);
      print_serial("PAGING: Out of WC MMIO virtual address space!\n");
      return 0;
    }
    next_wc_virt += total_size;
  } else {
    virt_start = next_mmio_virt;
    if (virt_start + total_size >= 0xE0000000ULL) {
      spinlock_irq_release(&mmio_lock);
      print_serial("PAGING: Out of MMIO virtual address space!\n");
      return 0;
    }
    next_mmio_virt += total_size;
  }
  spinlock_irq_release(&mmio_lock);

  for (uint64_t offset = 0; offset < total_size; offset += 0x1000) {
    uint64_t va = virt_start + offset;
    uint64_t pa = phys_aligned + offset;
    page_t *p = get_page(va, 1, kernel_pml4);
    if (!p) {
      print_serial("PAGING: Failed to get page table for MMIO mapping\n");
      for (uint64_t rollback = 0; rollback < offset; rollback += 0x1000) {
        page_t *rp = get_page(virt_start + rollback, 0, kernel_pml4);
        if (rp) {
          rp->present = 0;
          rp->frame = 0;
          invlpg(virt_start + rollback);
        }
      }
      return 0;
    }
    p->present = 1;
    p->rw = 1;
    p->user = 0;
    p->nx = 1;
    paging_apply_page_cache_mode(p, mode);
    p->frame = pa >> 12;
    invlpg(va);
  }

  paging_mark_direct_map_cache(kernel_pml4, phys_aligned, total_size, mode);

  if (use_wc_arena) {
    spinlock_irq_acquire(&mmio_lock);
    if (wc_cache_count < MAX_WC_CACHE_ENTRIES) {
      wc_cache[wc_cache_count].phys_aligned = phys_aligned;
      wc_cache[wc_cache_count].total_size = total_size;
      wc_cache[wc_cache_count].virt_start = virt_start;
      wc_cache_count++;
    }
    spinlock_irq_release(&mmio_lock);
  }

  return (void *)(uintptr_t)(virt_start + page_offset);
}

void *paging_map_mmio(uint64_t physical_addr, uint64_t size) {
  return paging_map_mmio_internal(physical_addr, size, PAGING_CACHE_UC, 0);
}

void *paging_map_mmio_mode(uint64_t physical_addr, uint64_t size,
                           paging_cache_mode_t mode) {
  return paging_map_mmio_internal(physical_addr, size, mode,
                                  mode == PAGING_CACHE_WC);
}

void *paging_map_wc(uint64_t physical_addr, uint64_t size) {
  return paging_map_mmio_internal(physical_addr, size, PAGING_CACHE_WC, 1);
}

void paging_unmap_mmio(void *virt_addr, uint64_t size) {
  if (!virt_addr || size == 0 || !kernel_pml4) return;
  uint64_t va_start = (uint64_t)(uintptr_t)virt_addr & ~0xFFFULL;
  uint64_t total_size = (((uint64_t)(uintptr_t)virt_addr & 0xFFFULL) + size + 0xFFFULL) & ~0xFFFULL;

  for (uint64_t offset = 0; offset < total_size; offset += 0x1000) {
    uint64_t va = va_start + offset;
    page_t *p = get_page(va, 0, kernel_pml4);
    if (p) {
      p->present = 0;
      p->frame = 0;
      invlpg(va);
    }
  }
}

void paging_unmap_wc(void *virt_addr, uint64_t size) {
  if (!virt_addr || size == 0) return;
  uint64_t va_start = (uint64_t)(uintptr_t)virt_addr & ~0xFFFULL;
  spinlock_irq_acquire(&mmio_lock);
  for (int i = 0; i < wc_cache_count; i++) {
    if (wc_cache[i].virt_start == va_start) {
      wc_cache[i] = wc_cache[wc_cache_count - 1];
      wc_cache_count--;
      break;
    }
  }
  spinlock_irq_release(&mmio_lock);
  paging_unmap_mmio(virt_addr, size);
}
