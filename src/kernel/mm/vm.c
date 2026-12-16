// vm.c - Virtual Memory management layer implementation (OSTEP Ch. 18-20)
#include "vm.h"
#include "../hal/paging.h"
#include "../hal/tlb.h"
#include "../string.h"
#include "../sched/task.h"
#include "heap.h"
#include "../../fs/vfs.h"

// Demand Paging telemetry counters (OSTEP Ch. 21)
volatile uint64_t demand_fault_count = 0;
volatile uint64_t demand_page_alloc_count = 0;
volatile uint64_t madvise_reclaim_count = 0;
volatile uint64_t madvise_call_count = 0;

extern void print_serial(const char *);
extern void k_itoa(int n, char s[]);
extern void k_itoa_hex(uint32_t n, char s[]);

int vm_lookup(pml4_table_t *pml4, uint64_t va, int *present, uint64_t *frame, uint64_t *flags, int *level) {
  if (present) *present = 0;
  if (frame)   *frame = 0;
  if (flags)   *flags = 0;
  if (level)   *level = VM_LEVEL_NONE;

  if (!pml4) return -1;

  uint64_t pml4_idx = (va >> 39) & 0x1FF;
  uint64_t pdpt_idx = (va >> 30) & 0x1FF;
  uint64_t pd_idx   = (va >> 21) & 0x1FF;
  uint64_t pt_idx   = (va >> 12) & 0x1FF;

  uint64_t pml4e = pml4->pdpt_physical[pml4_idx];
  if (!(pml4e & 0x1)) return 0;

  page_directory_pointer_t *pdpt = (page_directory_pointer_t *)page_table_virt(pml4e & ~0xFFFULL);
  uint64_t pdpte = pdpt->directories_physical[pdpt_idx];
  if (!(pdpte & 0x1)) return 0;

  // 1GB huge page leaf
  if (pdpte & 0x80) {
    if (present) *present = 1;
    if (frame)   *frame = (pdpte & 0x000FFFFFC0000000ULL) >> 12;
    if (flags)   *flags = pdpte & 0xFFFULL;
    if (level)   *level = VM_LEVEL_1G;
    return 0;
  }

  page_directory_t *pd = (page_directory_t *)page_table_virt(pdpte & ~0xFFFULL);
  uint64_t pde = pd->tables_physical[pd_idx];
  if (!(pde & 0x1)) return 0;

  // 2MB huge page leaf
  if (pde & 0x80) {
    if (present) *present = 1;
    if (frame)   *frame = (pde & 0x000FFFFFFFE00000ULL) >> 12;
    if (flags)   *flags = pde & 0xFFFULL;
    if (level)   *level = VM_LEVEL_2M;
    return 0;
  }

  page_table_t *pt = (page_table_t *)page_table_virt(pde & ~0xFFFULL);
  page_t *p = &pt->pages[pt_idx];
  uint64_t raw = *(uint64_t *)p;
  if (!(raw & 0x1)) return 0;

  if (present) *present = 1;
  if (frame)   *frame = p->frame;
  if (flags)   *flags = raw & 0xFFFULL;
  if (level)   *level = VM_LEVEL_4K;
  return 0;
}

int vm_is_present(pml4_table_t *pml4, uint64_t va) {
  int present = 0;
  uint64_t flags = 0;
  if (vm_lookup(pml4, va, &present, 0, &flags, 0) == 0) {
    // Only consider user VMA pages (user bit 0x4 or PROT_NONE software bit 0x400) as present.
    // Supervisor-only identity pages must not be treated as user mappings.
    return present && ((flags & 0x4) || (flags & (1ULL << 10)));
  }
  return 0;
}

int vm_count_present(pml4_table_t *pml4, uint64_t start, uint64_t end) {
  if (!pml4 || start >= end) return 0;
  int count = 0;
  uint64_t va = start & ~0xFFFULL;

  while (va < end) {
    uint64_t pml4_idx = (va >> 39) & 0x1FF;
    uint64_t pml4e = pml4->pdpt_physical[pml4_idx];
    if (!(pml4e & 0x1)) {
      uint64_t next = (va + 0x8000000000ULL) & ~(0x8000000000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    page_directory_pointer_t *pdpt = (page_directory_pointer_t *)page_table_virt(pml4e & ~0xFFFULL);
    uint64_t pdpt_idx = (va >> 30) & 0x1FF;
    uint64_t pdpte = pdpt->directories_physical[pdpt_idx];
    if (!(pdpte & 0x1)) {
      uint64_t next = (va + 0x40000000ULL) & ~(0x40000000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    if (pdpte & 0x80) { // 1GB page
      if (pdpte & 0x4) { // user page
        count += 0x40000;
      }
      uint64_t next = (va + 0x40000000ULL) & ~(0x40000000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    page_directory_t *pd = (page_directory_t *)page_table_virt(pdpte & ~0xFFFULL);
    uint64_t pd_idx = (va >> 21) & 0x1FF;
    uint64_t pde = pd->tables_physical[pd_idx];
    if (!(pde & 0x1)) {
      uint64_t next = (va + 0x200000ULL) & ~(0x200000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    if (pde & 0x80) { // 2MB page
      if (pde & 0x4) { // user page
        count += 512;
      }
      uint64_t next = (va + 0x200000ULL) & ~(0x200000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    page_table_t *pt = (page_table_t *)page_table_virt(pde & ~0xFFFULL);
    uint64_t pt_idx = (va >> 12) & 0x1FF;
    page_t *p = &pt->pages[pt_idx];
    if (p->present && p->user) {
      count++;
    }
    va += 0x1000;
  }
  return count;
}

int vm_unmap_range(pml4_table_t *pml4, uint64_t start, uint64_t len) {
  if (!pml4 || len == 0) return 0;
  int unmapped = 0;
  uint64_t end = start + len;
  uint64_t va = start & ~0xFFFULL;

  while (va < end) {
    uint64_t pml4_idx = (va >> 39) & 0x1FF;
    uint64_t pml4e = pml4->pdpt_physical[pml4_idx];
    if (!(pml4e & 0x1)) {
      uint64_t next = (va + 0x8000000000ULL) & ~(0x8000000000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    page_directory_pointer_t *pdpt = (page_directory_pointer_t *)page_table_virt(pml4e & ~0xFFFULL);
    uint64_t pdpt_idx = (va >> 30) & 0x1FF;
    uint64_t pdpte = pdpt->directories_physical[pdpt_idx];
    if (!(pdpte & 0x1)) {
      uint64_t next = (va + 0x40000000ULL) & ~(0x40000000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    if (pdpte & 0x80) { // 1GB leaf
      pdpt->directories_physical[pdpt_idx] = 0;
      unmapped += 0x40000;
      uint64_t next = (va + 0x40000000ULL) & ~(0x40000000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    page_directory_t *pd = (page_directory_t *)page_table_virt(pdpte & ~0xFFFULL);
    uint64_t pd_idx = (va >> 21) & 0x1FF;
    uint64_t pde = pd->tables_physical[pd_idx];
    if (!(pde & 0x1)) {
      uint64_t next = (va + 0x200000ULL) & ~(0x200000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    if (pde & 0x80) { // 2MB leaf
      pd->tables_physical[pd_idx] = 0;
      unmapped += 512;
      uint64_t next = (va + 0x200000ULL) & ~(0x200000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    page_table_t *pt = (page_table_t *)page_table_virt(pde & ~0xFFFULL);
    uint64_t pt_idx = (va >> 12) & 0x1FF;
    page_t *p = &pt->pages[pt_idx];
    if (p->present && p->user) {
      uint64_t frame_phys = ((uint64_t)p->frame) << 12;
      frame_ref_dec64(frame_phys);
      *(uint64_t *)p = 0;
      unmapped++;
    }
    va += 0x1000;
  }

  uint64_t target_cr3 = pml4 ? virt_to_phys((uint64_t)pml4) : 0;
  smp_tlb_shootdown(target_cr3, start, len);
  return unmapped;
}

int vm_pte_accessed(pml4_table_t *pml4, uint64_t va) {
  if (!pml4) return 0;
  page_t *p = get_page(va, 0, pml4);
  if (p && p->present) {
    return p->accessed ? 1 : 0;
  }
  return 0;
}

void vm_pte_clear_accessed(pml4_table_t *pml4, uint64_t va) {
  if (!pml4) return;
  page_t *p = get_page(va, 0, pml4);
  if (p && p->present) {
    p->accessed = 0;
    invlpg(va);
  }
}

int vm_pte_cow(pml4_table_t *pml4, uint64_t va) {
  if (!pml4) return 0;
  page_t *p = get_page(va, 0, pml4);
  if (p && p->present) {
    return p->cow ? 1 : 0;
  }
  return 0;
}

int vm_count_cow(pml4_table_t *pml4) {
  if (!pml4) return 0;
  int count = 0;
  uint64_t va = 0;
  uint64_t end = 0xC0000000ULL;

  while (va < end) {
    uint64_t pml4_idx = (va >> 39) & 0x1FF;
    uint64_t pml4e = pml4->pdpt_physical[pml4_idx];
    if (!(pml4e & 0x1)) {
      uint64_t next = (va + 0x8000000000ULL) & ~(0x8000000000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    page_directory_pointer_t *pdpt = (page_directory_pointer_t *)page_table_virt(pml4e & ~0xFFFULL);
    uint64_t pdpt_idx = (va >> 30) & 0x1FF;
    uint64_t pdpte = pdpt->directories_physical[pdpt_idx];
    if (!(pdpte & 0x1)) {
      uint64_t next = (va + 0x40000000ULL) & ~(0x40000000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    if (pdpte & 0x80) {
      uint64_t next = (va + 0x40000000ULL) & ~(0x40000000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    page_directory_t *pd = (page_directory_t *)page_table_virt(pdpte & ~0xFFFULL);
    uint64_t pd_idx = (va >> 21) & 0x1FF;
    uint64_t pde = pd->tables_physical[pd_idx];
    if (!(pde & 0x1)) {
      uint64_t next = (va + 0x200000ULL) & ~(0x200000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    if (pde & 0x80) {
      uint64_t next = (va + 0x200000ULL) & ~(0x200000ULL - 1);
      if (next <= va) break;
      va = next;
      continue;
    }

    page_table_t *pt = (page_table_t *)page_table_virt(pde & ~0xFFFULL);
    uint64_t pt_idx = (va >> 12) & 0x1FF;
    page_t *p = &pt->pages[pt_idx];
    if (p->present && p->user && p->cow) {
      count++;
    }
    va += 0x1000;
  }
  return count;
}

int vm_walk(pml4_table_t *pml4, vm_walk_cb cb, void *arg) {
  if (!pml4 || !cb) return -1;
  for (uint64_t pml4_idx = 0; pml4_idx < 512; pml4_idx++) {
    uint64_t pml4e = pml4->pdpt_physical[pml4_idx];
    if (!(pml4e & 0x1)) continue;

    page_directory_pointer_t *pdpt = (page_directory_pointer_t *)page_table_virt(pml4e & ~0xFFFULL);
    for (uint64_t pdpt_idx = 0; pdpt_idx < 512; pdpt_idx++) {
      uint64_t pdpte = pdpt->directories_physical[pdpt_idx];
      if (!(pdpte & 0x1)) continue;

      if (pdpte & 0x80) { // 1GB leaf
        uint64_t va = (pml4_idx << 39) | (pdpt_idx << 30);
        if (va & (1ULL << 47)) va |= 0xFFFF000000000000ULL;
        uint64_t pa = pdpte & 0x000FFFFFC0000000ULL;
        int res = cb(va, pa, pdpte & 0xFFFULL, VM_LEVEL_1G, arg);
        if (res != 0) return res;
        continue;
      }

      page_directory_t *pd = (page_directory_t *)page_table_virt(pdpte & ~0xFFFULL);
      for (uint64_t pd_idx = 0; pd_idx < 512; pd_idx++) {
        uint64_t pde = pd->tables_physical[pd_idx];
        if (!(pde & 0x1)) continue;

        if (pde & 0x80) { // 2MB leaf
          uint64_t va = (pml4_idx << 39) | (pdpt_idx << 30) | (pd_idx << 21);
          if (va & (1ULL << 47)) va |= 0xFFFF000000000000ULL;
          uint64_t pa = pde & 0x000FFFFFFFE00000ULL;
          int res = cb(va, pa, pde & 0xFFFULL, VM_LEVEL_2M, arg);
          if (res != 0) return res;
          continue;
        }

        page_table_t *pt = (page_table_t *)page_table_virt(pde & ~0xFFFULL);
        for (uint64_t pt_idx = 0; pt_idx < 512; pt_idx++) {
          page_t *p = &pt->pages[pt_idx];
          uint64_t raw = *(uint64_t *)p;
          if (!(raw & 0x1)) continue;

          uint64_t va = (pml4_idx << 39) | (pdpt_idx << 30) | (pd_idx << 21) | (pt_idx << 12);
          if (va & (1ULL << 47)) va |= 0xFFFF000000000000ULL;
          uint64_t pa = (uint64_t)p->frame << 12;
          int res = cb(va, pa, raw & 0xFFFULL, VM_LEVEL_4K, arg);
          if (res != 0) return res;
        }
      }
    }
  }
  return 0;
}

void vm_print_stats(pml4_table_t *pml4) {
  char buf[32];
  print_serial("[VM STATS] PML4: 0x");
  k_itoa_hex((uint32_t)(uintptr_t)pml4, buf);
  print_serial(buf);
  print_serial("\n");

  if (pml4) {
    int user_pages = vm_count_present(pml4, 0, 0xC0000000);
    int cow_pages = vm_count_cow(pml4);
    print_serial("  User Pages Present: ");
    k_itoa(user_pages, buf);
    print_serial(buf);
    print_serial(" (");
    char kb_buf[32];
    k_itoa(user_pages * 4, kb_buf);
    print_serial(kb_buf);
    print_serial(" KB)\n");
    print_serial("  COW Pages Present:  ");
    k_itoa(cow_pages, buf);
    print_serial(buf);
    print_serial("\n");
  }

  print_serial("  tlb_invlpg_count: ");
  k_itoa((int)tlb_invlpg_count, buf);
  print_serial(buf);
  print_serial("\n  tlb_full_flush_count: ");
  k_itoa((int)tlb_full_flush_count, buf);
  print_serial(buf);
  print_serial("\n  tlb_context_switch_flush_count: ");
  k_itoa((int)tlb_context_switch_flush_count, buf);
  print_serial(buf);
  print_serial("\n  demand_fault_count: ");
  k_itoa((int)demand_fault_count, buf);
  print_serial(buf);
  print_serial("\n  demand_page_alloc_count: ");
  k_itoa((int)demand_page_alloc_count, buf);
  print_serial(buf);
  print_serial("\n  madvise_call_count: ");
  k_itoa((int)madvise_call_count, buf);
  print_serial(buf);
  print_serial("\n  madvise_reclaim_count: ");
  k_itoa((int)madvise_reclaim_count, buf);
  print_serial(buf);
  print_serial(" pages\n");
}

// --- Demand Paging / Lazy Allocation (OSTEP Ch. 21) ---

static int vm_regions_overlap(struct task *t, uint64_t start, uint64_t len) {
  uint64_t end = start + len;
  for (int i = 0; i < t->vma_count; i++) {
    uint64_t r_start = t->vmas[i].start;
    uint64_t r_end = r_start + t->vmas[i].len;
    if (end > r_start && start < r_end) {
      return 1;
    }
  }
  return 0;
}

int vm_region_add(struct task *t, uint64_t start, uint64_t len, uint32_t perms) {
  if (!t || len == 0) return -1;
  if (start + len < start) return -1; // overflow
  if (start + len > 0xC0000000ULL) return -1; // kernel boundary
  if (t->vma_count >= VM_MAX_REGIONS) return -1;
  if (vm_regions_overlap(t, start, len)) return -1;

  t->vmas[t->vma_count].start = start;
  t->vmas[t->vma_count].len = len;
  t->vmas[t->vma_count].perms = perms;
  t->vmas[t->vma_count].flags = VMA_ANON;
  t->vmas[t->vma_count].fd = -1;
  t->vmas[t->vma_count].foff = 0;
  t->vma_count++;
  return 0;
}

int vm_region_add_file(struct task *t, uint64_t start, uint64_t len, uint32_t perms, int fd, uint64_t foff) {
  if (!t || len == 0) return -1;
  if (fd < 0 || fd >= MAX_FD) return -1;
  if ((foff & 0xFFFULL) != 0) return -1;
  if (start + len < start) return -1; // overflow
  if (start + len > 0xC0000000ULL) return -1; // kernel boundary
  if (t->vma_count >= VM_MAX_REGIONS) return -1;
  if (vm_regions_overlap(t, start, len)) return -1;

  t->vmas[t->vma_count].start = start;
  t->vmas[t->vma_count].len = len;
  t->vmas[t->vma_count].perms = perms;
  t->vmas[t->vma_count].flags = VMA_FILE;
  t->vmas[t->vma_count].fd = fd;
  t->vmas[t->vma_count].foff = foff;
  t->vma_count++;
  return 0;
}

int vm_region_add_shared(struct task *t, uint64_t start, uint64_t len, uint32_t perms, int fd, uint64_t foff) {
  if (!t || len == 0) return -1;
  if ((foff & 0xFFFULL) != 0) return -1;
  if (start + len < start) return -1;
  if (start + len > 0xC0000000ULL) return -1;
  if (t->vma_count >= VM_MAX_REGIONS) return -1;
  if (vm_regions_overlap(t, start, len)) return -1;

  t->vmas[t->vma_count].start = start;
  t->vmas[t->vma_count].len = len;
  t->vmas[t->vma_count].perms = perms;
  t->vmas[t->vma_count].flags = VMA_FILE | VMA_SHARED;
  t->vmas[t->vma_count].fd = fd;
  t->vmas[t->vma_count].foff = foff;
  t->vma_count++;
  return 0;
}

int vm_region_remove(struct task *t, uint64_t start) {
  if (!t) return -1;
  for (int i = 0; i < t->vma_count; i++) {
    uint64_t r_start = t->vmas[i].start;
    uint64_t r_end = r_start + t->vmas[i].len;
    if (start >= r_start && start < r_end) {
      if (t->vmas[i].flags & VMA_SEALED) return -1;
      for (int j = i; j < t->vma_count - 1; j++) {
        t->vmas[j] = t->vmas[j + 1];
      }
      t->vma_count--;
      return 0;
    }
  }
  return -1;
}

// Helper: insert a VMA at position idx, shifting everything after it.
// Returns 0 on success, -1 if the VMA array is full.
static int vma_insert_at(struct task *t, int idx, const vma_t *v) {
  if (t->vma_count >= VM_MAX_REGIONS) return -1;
  for (int j = t->vma_count; j > idx; j--) {
    t->vmas[j] = t->vmas[j - 1];
  }
  t->vmas[idx] = *v;
  t->vma_count++;
  return 0;
}

// Helper: remove VMA at position idx.
static void vma_remove_at(struct task *t, int idx) {
  for (int j = idx; j < t->vma_count - 1; j++) {
    t->vmas[j] = t->vmas[j + 1];
  }
  t->vma_count--;
}

static int vm_range_has_sealed(struct task *t, uint64_t start, uint64_t end) {
  if (!t || end <= start) return 0;
  for (int i = 0; i < t->vma_count; i++) {
    uint64_t r_start = t->vmas[i].start;
    uint64_t r_end = r_start + t->vmas[i].len;
    if (end > r_start && start < r_end && (t->vmas[i].flags & VMA_SEALED)) {
      return 1;
    }
  }
  return 0;
}

// Remove (unmap) a range [start, start+len) from the VMA list.
// Handles partial overlaps by splitting VMAs.  Does NOT touch page tables;
// the caller is responsible for calling vm_unmap_range() on the HW side.
int vm_region_remove_range(struct task *t, uint64_t start, uint64_t len) {
  if (!t || len == 0) return -1;
  uint64_t end = start + len;
  if (end < start) return -1;
  if (vm_range_has_sealed(t, start, end)) return -1;

  for (int i = 0; i < t->vma_count; /* advanced inside */) {
    uint64_t r_start = t->vmas[i].start;
    uint64_t r_end   = r_start + t->vmas[i].len;

    // No overlap — skip
    if (end <= r_start || start >= r_end) {
      i++;
      continue;
    }

    // Case 1: Range covers the entire VMA → remove it
    if (start <= r_start && end >= r_end) {
      vma_remove_at(t, i);
      // Don't advance i — the next VMA slid into this slot
      continue;
    }

    // Case 2: Hole punched in the middle → split into two
    if (start > r_start && end < r_end) {
      // Right fragment
      vma_t right;
      right.start = end;
      right.len   = r_end - end;
      right.perms = t->vmas[i].perms;
      right.flags = t->vmas[i].flags;
      right.fd    = t->vmas[i].fd;
      right.foff  = t->vmas[i].foff + (end - r_start);

      // Shrink the existing VMA to be the left fragment
      t->vmas[i].len = start - r_start;

      // Insert right fragment after the current VMA
      if (vma_insert_at(t, i + 1, &right) != 0) {
        // Out of VMA slots — best-effort: left fragment already correct
        return -1;
      }
      // Both fragments are done, skip past them
      i += 2;
      continue;
    }

    // Case 3: Range clips the start of the VMA
    if (start <= r_start && end < r_end) {
      uint64_t trim = end - r_start;
      t->vmas[i].start += trim;
      t->vmas[i].len   -= trim;
      t->vmas[i].foff  += trim;
      i++;
      continue;
    }

    // Case 4: Range clips the end of the VMA
    if (start > r_start && end >= r_end) {
      t->vmas[i].len = start - r_start;
      i++;
      continue;
    }

    i++;
  }
  return 0;
}

// Shared VMA split-and-update helper: applies either new perms or extra flag bits across [start, end).
static int vma_apply_range_attr(struct task *t, uint64_t start, uint64_t end,
                                int set_perms, uint32_t perms, uint32_t or_flags) {
  for (int i = 0; i < t->vma_count; /* advanced inside */) {
    uint64_t r_start = t->vmas[i].start;
    uint64_t r_end   = r_start + t->vmas[i].len;

    if (end <= r_start || start >= r_end) {
      i++;
      continue;
    }

    // Case 1: VMA is fully inside [start, end)
    if (start <= r_start && end >= r_end) {
      if (set_perms) t->vmas[i].perms = perms;
      t->vmas[i].flags |= or_flags;
      i++;
      continue;
    }

    // Case 2: [start, end) strictly inside VMA -> 3-way split
    if (start > r_start && end < r_end) {
      vma_t mid = t->vmas[i];
      mid.start = start;
      mid.len   = end - start;
      if (set_perms) mid.perms = perms;
      mid.flags |= or_flags;
      mid.foff  = t->vmas[i].foff + (start - r_start);

      vma_t right = t->vmas[i];
      right.start = end;
      right.len   = r_end - end;
      right.foff  = t->vmas[i].foff + (end - r_start);

      t->vmas[i].len = start - r_start;
      if (vma_insert_at(t, i + 1, &mid) != 0) return -1;
      if (vma_insert_at(t, i + 2, &right) != 0) return -1;
      i += 3;
      continue;
    }

    // Case 3: [start, end) clips start of VMA
    if (start <= r_start && end < r_end) {
      vma_t right = t->vmas[i];
      right.start = end;
      right.len   = r_end - end;
      right.foff  = t->vmas[i].foff + (end - r_start);

      t->vmas[i].len = end - r_start;
      if (set_perms) t->vmas[i].perms = perms;
      t->vmas[i].flags |= or_flags;

      if (vma_insert_at(t, i + 1, &right) != 0) return -1;
      i += 2;
      continue;
    }

    // Case 4: [start, end) clips end of VMA
    if (start > r_start && end >= r_end) {
      vma_t right = t->vmas[i];
      right.start = start;
      right.len   = r_end - start;
      if (set_perms) right.perms = perms;
      right.flags |= or_flags;
      right.foff  = t->vmas[i].foff + (start - r_start);

      t->vmas[i].len = start - r_start;
      if (vma_insert_at(t, i + 1, &right) != 0) return -1;
      i += 2;
      continue;
    }

    i++;
  }
  return 0;
}

int vm_region_protect(struct task *t, uint64_t start, uint64_t len, uint32_t perms) {
  if (!t || len == 0) return -1;
  uint64_t end = start + len;
  if (end < start) return -1;
  if (vm_range_has_sealed(t, start, end)) return -1;

  if (vma_apply_range_attr(t, start, end, 1, perms, 0) != 0) {
    return -1;
  }

  for (uint64_t va = start; va < end; va += 4096) {
    paging_update_user_page_perms(t->pagedir, va, perms);
  }

  return 0;
}

int vm_region_seal(struct task *t, uint64_t start, uint64_t len) {
  if (!t || len == 0) return -1;
  uint64_t aligned_start = start & ~0xFFFULL;
  uint64_t aligned_end = (start + len + 4095ULL) & ~0xFFFULL;
  if (aligned_end <= aligned_start) return -1;
  if (!vm_is_range_mapped(t, aligned_start, aligned_end - aligned_start)) {
    return -12; // -ENOMEM
  }
  return vma_apply_range_attr(t, aligned_start, aligned_end, 0, 0, VMA_SEALED);
}

int vm_demand_fault_resolve(struct task *t, uint64_t va) {
  if (!t || !t->pagedir || va >= 0xC0000000ULL) return 0;

  uint64_t page_va = va & ~0xFFFULL;
  vma_t *matched_vma = 0;

  for (int i = 0; i < t->vma_count; i++) {
    uint64_t r_start = t->vmas[i].start;
    uint64_t r_end = r_start + t->vmas[i].len;
    if (page_va >= r_start && page_va < r_end) {
      matched_vma = &t->vmas[i];
      break;
    }
  }
  if (!matched_vma || matched_vma->perms == 0) return 0; // PROT_NONE traps on fault

  if (vm_is_present(t->pagedir, page_va)) return 0;

  vfs_stat_t st;
  if (matched_vma->flags & VMA_FILE) {
    if (vfs_fstat(matched_vma->fd, &st) != 0) {
      return 0; // closed / invalid fd -> crash path
    }
  }

  uint64_t phys = frame_alloc64();
  if (!phys) return 0;
  void *buf = page_table_virt(phys);

  memset(buf, 0, 4096);

  if (matched_vma->flags & VMA_FILE) {
    uint64_t file_off = matched_vma->foff + (page_va - matched_vma->start);
    if (file_off < (uint64_t)st.st_size) {
      uint64_t avail = (uint64_t)st.st_size - file_off;
      uint32_t to_read = (uint32_t)(avail < 4096 ? avail : 4096);
      if (vfs_pread(matched_vma->fd, (uint8_t *)buf, to_read, (uint32_t)file_off) < 0) {
        frame_free64(phys);
        return 0;
      }
    }
    // Beyond EOF: remains zero-filled from memset
  }

  paging_map_user_page(t->pagedir, page_va, phys, matched_vma->perms);
  invlpg(page_va);
  tlb_invlpg_count++;
  demand_page_alloc_count++;
  return 1;
}

int vm_count_regions(struct task *t) {
  if (!t) return 0;
  return t->vma_count;
}

int vm_count_file_regions(struct task *t) {
  if (!t) return 0;
  int count = 0;
  for (int i = 0; i < t->vma_count; i++) {
    if (t->vmas[i].flags & VMA_FILE) {
      count++;
    }
  }
  return count;
}

uint64_t vm_region_total_bytes(struct task *t) {
  if (!t) return 0;
  uint64_t total = 0;
  for (int i = 0; i < t->vma_count; i++) {
    total += t->vmas[i].len;
  }
  return total;
}

// Check if a range [start, start + len) is covered by mapped VMAs (or page directory)
int vm_is_range_mapped(struct task *t, uint64_t start, uint64_t len) {
  if (!t || len == 0) return 0;
  uint64_t cur = start;
  uint64_t end = start + len;
  if (end < start) return 0; // overflow

  if (t->vma_count > 0) {
    while (cur < end) {
      int found = 0;
      for (int i = 0; i < t->vma_count; i++) {
        uint64_t r_start = t->vmas[i].start;
        uint64_t r_end = r_start + t->vmas[i].len;
        if (cur >= r_start && cur < r_end) {
          cur = r_end;
          found = 1;
          break;
        }
      }
      if (!found) return 0;
    }
    return 1;
  }

  // Fallback: check if at least one page is present in hardware page directory
  if (t->pagedir) {
    return vm_count_present(t->pagedir, start, end) > 0;
  }
  return 0;
}

uint64_t vm_find_free_addr(struct task *t, uint64_t start_hint) {
  uint64_t highest = start_hint ? ((start_hint + 4095ULL) & ~4095ULL) : 0x40000000ULL;
  if (!t) return highest;
  for (int i = 0; i < t->vma_count; i++) {
    uint64_t vend = (t->vmas[i].start + t->vmas[i].len + 4095ULL) & ~4095ULL;
    if (vend > highest && vend < 0x70000000ULL) {
      highest = vend;
    }
  }
  return highest;
}

// madvise implementation (OSTEP Ch. 21 / Linux ABI)
// Reclaims physical frames on MADV_DONTNEED / MADV_FREE, pre-faults on MADV_WILLNEED,
// and configures fork inheritance on MADV_DONTFORK / MADV_DOFORK.
int vm_madvise(struct task *t, uint64_t start, uint64_t len, int advice) {
  if (!t || !t->pagedir) return -1;
  if (len == 0) return 0;

  // Linux madvise requires start address to be page-aligned
  if ((start & 0xFFFULL) != 0) return -22; // -EINVAL

  uint64_t aligned_len = (len + 4095ULL) & ~0xFFFULL;
  uint64_t end = start + aligned_len;
  if (end <= start || end > 0xC0000000ULL) return -22; // -EINVAL

  switch (advice) {
    case MADV_DONTNEED:
    case MADV_FREE:
    case MADV_REMOVE: {
      if (vm_range_has_sealed(t, start, end)) {
        return -1; // -EPERM: cannot discard/remove pages inside a VMA_SEALED region
      }
      if (!vm_is_range_mapped(t, start, aligned_len)) {
        return -12; // -ENOMEM: address range not mapped
      }
      // Reclaim physical frames, clear PTEs, and invalidate TLB
      // NOTE: VMAs remain intact so future accesses demand-allocate fresh zeroed frames.
      int unmapped = vm_unmap_range(t->pagedir, start, aligned_len);
      madvise_call_count++;
      madvise_reclaim_count += unmapped;
      return 0;
    }

    case MADV_WILLNEED: {
      if (!vm_is_range_mapped(t, start, aligned_len)) {
        return -12; // -ENOMEM
      }
      // Pre-fault pages into page directory
      for (uint64_t va = start; va < end; va += 4096) {
        if (!vm_is_present(t->pagedir, va)) {
          vm_demand_fault_resolve(t, va);
        }
      }
      madvise_call_count++;
      return 0;
    }

    case MADV_DONTFORK: {
      if (!vm_is_range_mapped(t, start, aligned_len)) {
        return -12; // -ENOMEM
      }
      // Split VMAs so the range boundaries align cleanly
      for (int i = 0; i < t->vma_count; /* advanced inside */) {
        uint64_t r_start = t->vmas[i].start;
        uint64_t r_end   = r_start + t->vmas[i].len;
        if (end <= r_start || start >= r_end) {
          i++;
          continue;
        }
        if (start <= r_start && end >= r_end) {
          t->vmas[i].flags |= VMA_DONTFORK;
          i++;
          continue;
        }
        if (start > r_start && end < r_end) {
          vma_t mid, right;
          mid.start = start;
          mid.len   = end - start;
          mid.perms = t->vmas[i].perms;
          mid.flags = t->vmas[i].flags | VMA_DONTFORK;
          mid.fd    = t->vmas[i].fd;
          mid.foff  = t->vmas[i].foff + (start - r_start);

          right.start = end;
          right.len   = r_end - end;
          right.perms = t->vmas[i].perms;
          right.flags = t->vmas[i].flags;
          right.fd    = t->vmas[i].fd;
          right.foff  = t->vmas[i].foff + (end - r_start);

          t->vmas[i].len = start - r_start;
          if (vma_insert_at(t, i + 1, &mid) != 0) return -1;
          if (vma_insert_at(t, i + 2, &right) != 0) return -1;
          i += 3;
          continue;
        }
        if (start <= r_start && end < r_end) {
          vma_t right;
          right.start = end;
          right.len   = r_end - end;
          right.perms = t->vmas[i].perms;
          right.flags = t->vmas[i].flags;
          right.fd    = t->vmas[i].fd;
          right.foff  = t->vmas[i].foff + (end - r_start);

          t->vmas[i].len   = end - r_start;
          t->vmas[i].flags |= VMA_DONTFORK;
          if (vma_insert_at(t, i + 1, &right) != 0) return -1;
          i += 2;
          continue;
        }
        if (start > r_start && end >= r_end) {
          vma_t right;
          right.start = start;
          right.len   = r_end - start;
          right.perms = t->vmas[i].perms;
          right.flags = t->vmas[i].flags | VMA_DONTFORK;
          right.fd    = t->vmas[i].fd;
          right.foff  = t->vmas[i].foff + (start - r_start);

          t->vmas[i].len = start - r_start;
          if (vma_insert_at(t, i + 1, &right) != 0) return -1;
          i += 2;
          continue;
        }
        i++;
      }
      madvise_call_count++;
      return 0;
    }

    case MADV_DOFORK: {
      if (!vm_is_range_mapped(t, start, aligned_len)) {
        return -12; // -ENOMEM
      }
      for (int i = 0; i < t->vma_count; i++) {
        uint64_t r_start = t->vmas[i].start;
        uint64_t r_end   = r_start + t->vmas[i].len;
        if (r_start >= start && r_end <= end) {
          t->vmas[i].flags &= ~VMA_DONTFORK;
        }
      }
      madvise_call_count++;
      return 0;
    }

    case MADV_NORMAL:
    case MADV_RANDOM:
    case MADV_SEQUENTIAL:
    case MADV_MERGEABLE:
    case MADV_UNMERGEABLE:
    case MADV_HUGEPAGE:
    case MADV_NOHUGEPAGE:
    case MADV_DONTDUMP:
    case MADV_DODUMP:
    case MADV_WIPEONFORK:
    case MADV_KEEPONFORK:
    case MADV_COLD:
    case MADV_PAGEOUT:
      madvise_call_count++;
      return 0;

    default:
      return -22; // -EINVAL: invalid advice
  }
}
