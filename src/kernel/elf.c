#include "elf.h"
#include "../fs/vfs.h"
#include "heap.h"
#include "hal/paging.h"
#include "string.h"
#include "task.h"
#include "isr.h"

extern void print_serial(const char *);

#define USER_STACK_TOP 0x70010000

// Forward declaration for the ELF segment mapping helper
int elf_map_segments(task_t *t, int fd, elf64_header_t *hdr,
                     uint64_t base_offset,
                     uint64_t *entry_out, uint64_t *base_out,
                     uint64_t *end_out);

int elf_map_segments(task_t *t, int fd, elf64_header_t *hdr,
                     uint64_t base_offset,
                     uint64_t *entry_out, uint64_t *base_out,
                     uint64_t *end_out) {
  uint64_t load_base = 0xFFFFFFFFFFFFFFFF;
  uint64_t load_end = 0;
  int has_load = 0;

  // First pass: find the lowest and highest virtual addresses across all PT_LOAD segments
  for (int i = 0; i < hdr->e_phnum; i++) {
    elf64_program_header_t ph;
    vfs_lseek(fd, hdr->e_phoff + i * hdr->e_phentsize, 0);
    if (vfs_read(fd, (uint8_t *)&ph, sizeof(elf64_program_header_t)) !=
        sizeof(elf64_program_header_t)) {
      return 0;
    }
    if (ph.p_type == PT_LOAD && ph.p_memsz > 0) {
      has_load = 1;
      uint64_t seg_va = ph.p_vaddr + base_offset;
      if (seg_va < load_base)
        load_base = seg_va;
      uint64_t end = seg_va + ph.p_memsz;
      if (end > load_end)
        load_end = end;
    }
  }

  if (!has_load || load_base == 0xFFFFFFFFFFFFFFFF)
    return 0;

  uint64_t vaddr_end = (load_end + 4095ULL) & ~4095ULL;

  // Second pass: map each PT_LOAD segment page-by-page non-contiguously
  for (int i = 0; i < hdr->e_phnum; i++) {
    elf64_program_header_t ph;
    vfs_lseek(fd, hdr->e_phoff + i * hdr->e_phentsize, 0);
    if (vfs_read(fd, (uint8_t *)&ph, sizeof(elf64_program_header_t)) !=
        sizeof(elf64_program_header_t)) {
      return 0;
    }

    if (ph.p_type != PT_LOAD || ph.p_memsz == 0)
      continue;

    uint64_t seg_va = ph.p_vaddr + base_offset;
    uint64_t page_start = seg_va & ~4095ULL;
    uint64_t page_end = (seg_va + ph.p_memsz + 4095ULL) & ~4095ULL;

    // Determine page permission flags (Present|User always enabled)
    int pflags = 0x3; // User, RW, Present
    if (ph.p_flags & PF_X) pflags |= 0x4; // Executable

    for (uint64_t page_va = page_start; page_va < page_end; page_va += 4096) {
      page_t *existing = get_page(page_va, 0, t->pagedir);
      uint32_t phys = 0;

      if (existing && existing->present && existing->user) {
        // Page already mapped for user (e.g. adjacent segment sharing a boundary page)
        phys = (uint32_t)(existing->frame << 12);
        if (pflags & 0x2) existing->rw = 1;
        if (pflags & 0x4) existing->nx = 0;
      } else {
        phys = frame_alloc();
        if (!phys) {
          print_serial("ELF: Out of physical frames during segment mapping\n");
          return 0;
        }
        void *dest_ptr = (phys < 0xC0000000ULL) ? (void *)(uintptr_t)phys : phys_to_virt((uint64_t)phys);
        memset(dest_ptr, 0, 4096);
        paging_map_user_page(t->pagedir, page_va, phys, pflags);
      }

      // If segment has file data overlapping this page, read it in
      if (ph.p_filesz > 0) {
        uint64_t file_data_start = seg_va;
        uint64_t file_data_end = seg_va + ph.p_filesz;

        uint64_t overlap_start = (page_va > file_data_start) ? page_va : file_data_start;
        uint64_t overlap_end = ((page_va + 4096) < file_data_end) ? (page_va + 4096) : file_data_end;

        if (overlap_start < overlap_end) {
          uint64_t bytes_to_read = overlap_end - overlap_start;
          uint64_t file_offset = ph.p_offset + (overlap_start - seg_va);
          uint64_t page_offset = overlap_start - page_va;

          void *dest_ptr = (phys < 0xC0000000ULL) ? (void *)(uintptr_t)phys : phys_to_virt((uint64_t)phys);
          vfs_lseek(fd, file_offset, 0);
          vfs_read(fd, (uint8_t *)dest_ptr + page_offset, (uint32_t)bytes_to_read);
        }
      }
    }
  }

  if (entry_out) *entry_out = hdr->e_entry + base_offset;
  if (base_out) *base_out = load_base;
  if (end_out) *end_out = vaddr_end;
  return 1;
}

int elf_load_into_process(task_t *t, const char *path, char *const argv[], char *const envp[]) {
  // ---- Open executable ----
  int fd = vfs_open(path, O_RDONLY);
  if (fd < 0) {
    print_serial("ELF: Failed to open file ");
    print_serial(path);
    print_serial("\n");
    return 0;
  }

  elf64_header_t exec_header;
  if (vfs_read(fd, (uint8_t *)&exec_header, sizeof(elf64_header_t)) !=
      sizeof(elf64_header_t)) {
    print_serial("ELF: Failed to read header\n");
    vfs_close(fd);
    return 0;
  }

  if (*(uint32_t *)exec_header.e_ident != ELF_MAGIC) {
    print_serial("ELF: Invalid magic\n");
    vfs_close(fd);
    return 0;
  }

  // ---- Scan program headers for interpreter path, PT_LOAD base, and PT_PHDR ----
  char interp_path[128];
  int has_interp = 0;
  uint64_t phdr_vaddr = 0;
  uint64_t exec_load_base = 0xFFFFFFFFFFFFFFFF;
  int has_gnu_ph = 0;

  for (int i = 0; i < exec_header.e_phnum; i++) {
    elf64_program_header_t ph;
    vfs_lseek(fd, exec_header.e_phoff + i * exec_header.e_phentsize, 0);
    vfs_read(fd, (uint8_t *)&ph, sizeof(elf64_program_header_t));

    if (ph.p_type == PT_INTERP) {
      if (ph.p_filesz < 128) {
        vfs_lseek(fd, ph.p_offset, 0);
        vfs_read(fd, (uint8_t *)interp_path, ph.p_filesz);
        interp_path[ph.p_filesz] = 0;
        has_interp = 1;
      }
    } else if (ph.p_type == PT_LOAD) {
      if (ph.p_vaddr < exec_load_base)
        exec_load_base = ph.p_vaddr;
    } else if (ph.p_type == PT_PHDR) {
      phdr_vaddr = ph.p_vaddr;
    } else if (ph.p_type == 0x6474E550 || ph.p_type == 0x6474E551 || ph.p_type == 0x6474E552) {
      has_gnu_ph = 1;
    }
  }

  if (exec_load_base == 0xFFFFFFFFFFFFFFFF)
    exec_load_base = 0;

  // Determine base offset for main executable:
  // If ET_DYN (PIE) with base 0, relocate to ELF_ET_DYN_EXEC_BASE (0x00400000)
  uint64_t exec_base_offset = 0;
  if (exec_header.e_type == ET_DYN && exec_load_base == 0) {
    exec_base_offset = ELF_ET_DYN_EXEC_BASE;
  }

  if (phdr_vaddr == 0) {
    phdr_vaddr = (exec_load_base + exec_base_offset) + exec_header.e_phoff;
  } else {
    phdr_vaddr += exec_base_offset;
  }

  uint64_t exec_entry = exec_header.e_entry + exec_base_offset;
  uint16_t exec_phnum = exec_header.e_phnum;
  uint16_t exec_phentsize = exec_header.e_phentsize;

  // ---- Map executable PT_LOAD segments ----
  uint64_t ignored_base;
  uint64_t exec_end = 0;
  if (!elf_map_segments(t, fd, &exec_header, exec_base_offset, &exec_entry, &ignored_base, &exec_end)) {
    print_serial("ELF: Failed to map executable segments\n");
    vfs_close(fd);
    return 0;
  }
  vfs_close(fd);

  // ---- Load interpreter if present ----
  uint64_t interp_entry = 0;
  uint64_t interp_base = 0;
  uint64_t interp_end = 0;

  if (has_interp) {
    // Mark this process as a Linux binary for syscall routing
    t->is_linux_process = 1;
    t->linux_brk_end = (exec_end + 4095ULL) & ~4095ULL;
    if (t->linux_brk_end > 0x20000000ULL) {
      t->linux_mmap_end = (t->linux_brk_end + 0x1000000ULL + 4095ULL) & ~4095ULL;
    } else {
      t->linux_mmap_end = 0x20000000ULL;
    }

    print_serial("ELF: Loading interpreter: ");
    print_serial(interp_path);
    print_serial("\n");

    int interp_fd = vfs_open(interp_path, O_RDONLY);
    if (interp_fd < 0) {
      print_serial("ELF: Failed to open interpreter\n");
      return 0;
    }

    elf64_header_t interp_header;
    if (vfs_read(interp_fd, (uint8_t *)&interp_header,
                 sizeof(elf64_header_t)) != sizeof(elf64_header_t)) {
      print_serial("ELF: Failed to read interpreter header\n");
      vfs_close(interp_fd);
      return 0;
    }

    if (*(uint32_t *)interp_header.e_ident != ELF_MAGIC) {
      print_serial("ELF: Invalid interpreter magic\n");
      vfs_close(interp_fd);
      return 0;
    }

    // ld-linux-x86-64.so.2 is an ET_DYN (position-independent) ELF with a default base of 0x0.
    // If mapped without a relocatable base offset, it collides with page zero or the main executable.
    // In PureOS's user virtual address space, we assign a dedicated high address (ELF_INTERP_BASE = 0x80000000).
    uint64_t interp_base_offset = 0;
    if (interp_header.e_type == ET_DYN) {
      interp_base_offset = ELF_INTERP_BASE;
    }

    if (!elf_map_segments(t, interp_fd, &interp_header, interp_base_offset,
                          &interp_entry, &interp_base, &interp_end)) {
      print_serial("ELF: Failed to map interpreter segments\n");
      vfs_close(interp_fd);
      return 0;
    }
    vfs_close(interp_fd);

    t->rip = interp_entry;
  } else {
    t->rip = exec_entry;

    // Detect static Linux ELFs: x86_64 machine (0x3E) with Linux OSABI (0x03),
    // or System V OSABI (0x00) but contains GNU-specific program headers.
    // Native PureOS binaries use OSABI 0x00 but do not have GNU program headers.
    uint8_t osabi = exec_header.e_ident[7]; // EI_OSABI
    uint16_t machine = exec_header.e_machine;
    if (machine == 0x3E && (osabi == 0x03 || (osabi == 0x00 && has_gnu_ph))) {
      print_serial("ELF: Detected static Linux x86_64 binary\n");
      t->is_linux_process = 1;
      t->linux_brk_end = (exec_end + 4095ULL) & ~4095ULL;
      if (t->linux_brk_end > 0x20000000ULL) {
        t->linux_mmap_end = (t->linux_brk_end + 0x1000000ULL + 4095ULL) & ~4095ULL;
      } else {
        t->linux_mmap_end = 0x20000000ULL;
      }
    }
  }

  // ---- Build user stack in System V AMD64 ABI format ----
  int argc = 0;
  if (argv) {
    while (argv[argc] && argc < 64) argc++;
  }
  if (argc == 0) {
    argc = 1;
  }
  static char *default_linux_envp[] = {
    "LD_LIBRARY_PATH=/lib64:/lib",
    "PATH=/bin:/usr/bin",
    0
  };
  int envc = 0;
  if (envp) {
    while (envp[envc] && envc < 64) envc++;
  }
  if (t->is_linux_process && envc == 0) {
    envp = default_linux_envp;
    envc = 2;
  }

  size_t path_len = strlen(path) + 1;
  size_t path_aligned = (path_len + 7) & ~7ULL;

  // Strings size:
  // AT_RANDOM (16) + AT_PLATFORM (8) + AT_EXECFN (path_aligned)
  size_t strings_size = 16 + 8 + path_aligned;
  for (int i = 0; i < argc; i++) {
    const char *s = (argv && argv[i]) ? argv[i] : path;
    size_t l = strlen(s) + 1;
    strings_size += (l + 7) & ~7ULL;
  }
  for (int i = 0; i < envc; i++) {
    size_t l = strlen(envp[i]) + 1;
    strings_size += (l + 7) & ~7ULL;
  }

  // Pointer section:
  // argc (8) + argv[0..argc-1] (argc*8) + NULL (8) + envp[0..envc-1] (envc*8) + NULL (8)
  size_t ptr_section = 8 + (argc * 8) + 8 + (envc * 8) + 8;
  size_t auxv_size = 17 * 16;
  size_t total_size = strings_size + auxv_size + ptr_section;
  total_size = (total_size + 15) & ~15ULL;

  uint64_t new_rsp = USER_STACK_TOP - total_size;

  // Compute addresses for string data placed below USER_STACK_TOP
  uint64_t curr_str = USER_STACK_TOP;
  curr_str -= 16;
  uint64_t at_random_addr = curr_str;

  curr_str -= 8;
  uint64_t at_platform_addr = curr_str;

  curr_str -= path_aligned;
  uint64_t at_execfn_addr = curr_str;

  uint64_t envp_addrs[64];
  for (int i = 0; i < envc; i++) {
    size_t l = strlen(envp[i]) + 1;
    size_t al = (l + 7) & ~7ULL;
    curr_str -= al;
    envp_addrs[i] = curr_str;
  }

  uint64_t argv_addrs[64];
  for (int i = 0; i < argc; i++) {
    const char *s = (argv && argv[i]) ? argv[i] : path;
    size_t l = strlen(s) + 1;
    size_t al = (l + 7) & ~7ULL;
    curr_str -= al;
    argv_addrs[i] = curr_str;
  }

  // Temporarily switch to the new task's address space to build its stack
  pml4_table_t *old_pml4 = get_current_task()->pagedir;
  switch_page_directory(t->pagedir);

  // Disable SMAP to allow kernel to write to user pages
  stac();

  // Write string data into user memory
  uint8_t *rnd_ptr = (uint8_t *)at_random_addr;
  for (int i = 0; i < 16; i++) {
    rnd_ptr[i] = (uint8_t)(t->id * 37 + i * 13);
  }
  strcpy((char *)at_platform_addr, "x86_64");
  memcpy((void *)at_execfn_addr, (const void *)path, path_len);

  for (int i = 0; i < envc; i++) {
    size_t l = strlen(envp[i]) + 1;
    memcpy((void *)envp_addrs[i], (const void *)envp[i], l);
  }
  for (int i = 0; i < argc; i++) {
    const char *s = (argv && argv[i]) ? argv[i] : path;
    size_t l = strlen(s) + 1;
    memcpy((void *)argv_addrs[i], (const void *)s, l);
  }

  // Write pointer table at new_rsp
  uint64_t p = new_rsp;
  *(uint64_t *)p = (uint64_t)argc; p += 8;

  for (int i = 0; i < argc; i++) {
    *(uint64_t *)p = argv_addrs[i]; p += 8;
  }
  *(uint64_t *)p = 0; p += 8; // argv NULL

  for (int i = 0; i < envc; i++) {
    *(uint64_t *)p = envp_addrs[i]; p += 8;
  }
  *(uint64_t *)p = 0; p += 8; // envp NULL

  // Auxiliary vector entries (AT_NULL last)
#define AUXV_PUSH(type, val) \
  do { \
    *(uint64_t *)p = (uint64_t)(type); p += 8; \
    *(uint64_t *)p = (uint64_t)(val);  p += 8; \
  } while (0)

  AUXV_PUSH(AT_PHDR, phdr_vaddr);
  AUXV_PUSH(AT_PHENT, exec_phentsize);
  AUXV_PUSH(AT_PHNUM, exec_phnum);
  AUXV_PUSH(AT_PAGESZ, 4096);
  AUXV_PUSH(AT_BASE, interp_base);
  AUXV_PUSH(AT_FLAGS, 0);
  AUXV_PUSH(AT_ENTRY, exec_entry);
  AUXV_PUSH(AT_UID, t->uid);
  AUXV_PUSH(AT_EUID, t->uid);
  AUXV_PUSH(AT_GID, t->gid);
  AUXV_PUSH(AT_EGID, t->gid);
  AUXV_PUSH(AT_SECURE, 0);
  AUXV_PUSH(AT_CLKTCK, 100); // 100 Hz clock
  AUXV_PUSH(AT_RANDOM, at_random_addr);
  AUXV_PUSH(AT_PLATFORM, at_platform_addr);
  AUXV_PUSH(AT_EXECFN, at_execfn_addr);
  AUXV_PUSH(AT_NULL, 0);

  // Re-enable SMAP
  clac();

  // Restore the calling task's address space
  switch_page_directory(old_pml4);

  t->user_rsp = new_rsp;
  
  // Update the iretq stack pointer and RIP on the kernel stack so it returns to the correctly sized user stack & entry
  if (t->rsp) {
    registers_t *regs = (registers_t *)t->rsp;
    regs->rsp = new_rsp;
    regs->rip = t->rip;
  }

  return 1;
}

int elf_load_file(const char *path) {
  int fd = vfs_open(path, O_RDONLY);
  if (fd < 0)
    return 0;

  elf64_header_t header;
  vfs_read(fd, (uint8_t *)&header, sizeof(elf64_header_t));
  vfs_close(fd);

  task_t *t = create_user_process(path, (void *)(uintptr_t)header.e_entry);
  if (!t)
    return 0;
  int ret = elf_load_into_process(t, path, 0, 0);
  if (ret) {
    char b[32];
    print_serial("ELF: launched pid=");
    k_itoa(t->id, b);
    print_serial(b);
    print_serial(" name=");
    print_serial(t->name);
    print_serial(" linux=");
    k_itoa(t->is_linux_process, b);
    print_serial(b);
    print_serial(" entry=0x");
    k_itoa_hex((uint32_t)(uintptr_t)t->rip, b);
    print_serial(b);
    print_serial(" prio=");
    k_itoa(t->priority, b);
    print_serial(b);
    print_serial(" slice=");
    k_itoa((int)t->time_slice, b);
    print_serial(b);
    print_serial("\n");
    __asm__ volatile("cli");
    spinlock_acquire(&task_queue_lock);
    task_t *cur = get_current_task();
    t->next = cur->next;
    cur->next = t;
    spinlock_release(&task_queue_lock);
    __asm__ volatile("sti");
  }
  return ret;
}
