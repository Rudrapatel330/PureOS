#include "ahci.h"
#include "disk.h"
#include "../kernel/heap.h"
#include "../kernel/spinlock.h"
#include "../kernel/string.h"
#include "ports.h"
#include "../kernel/paging.h"

extern void print_serial(const char *str);
extern void k_itoa(int n, char *s);
extern void k_itoa_hex(uint32_t n, char *s);

static volatile hba_mem_t *ahci_hba = 0;
static int ahci_sata_port = -1; // First SATA port found
static spinlock_irq_t ahci_io_lock = {{0}, 0};
static hba_cmd_header_t *ahci_port_clb[32] = {0};
static hba_cmd_table_t *ahci_port_ctbl[32][32] = {{0}};
static uint8_t *ahci_bounce_buf = 0;
static uint32_t ahci_bounce_phys = 0;

static inline void ahci_clflush_range(void *addr, uint32_t bytes) {
  uintptr_t p = (uintptr_t)addr & ~(uintptr_t)63U;
  uintptr_t end = (uintptr_t)addr + bytes;
  while (p < end) {
    __asm__ volatile("clflush (%0)" : : "r"(p) : "memory");
    p += 64;
  }
}

// Forward declarations for block device backend
int ahci_backend_read(uint32_t lba, uint32_t count, uint8_t *buf);
int ahci_backend_write(uint32_t lba, uint32_t count, const uint8_t *buf);

// --- Port type detection ---
static int check_type(volatile hba_port_t *port) {
  uint32_t ssts = port->ssts;
  uint8_t ipm = (ssts >> 8) & 0x0F;
  uint8_t det = ssts & 0x0F;

  if (det != HBA_PORT_DET_PRESENT || ipm != HBA_PORT_IPM_ACTIVE) {
    print_serial("AHCI: check_type failed! det=");
    char buf[16];
    k_itoa_hex(det, buf); print_serial(buf);
    print_serial(" ipm="); k_itoa_hex(ipm, buf); print_serial(buf);
    print_serial(" sig="); k_itoa_hex(port->sig, buf); print_serial(buf);
    print_serial("\n");
    return AHCI_DEV_NULL;
  }

  switch (port->sig) {
  case SATA_SIG_ATAPI:
    return AHCI_DEV_SATAPI;
  case SATA_SIG_SEMB:
    return AHCI_DEV_SEMB;
  case SATA_SIG_PM:
    return AHCI_DEV_PM;
  default:
    return AHCI_DEV_SATA;
  }
}

// --- Stop command engine on a port ---
static void ahci_stop_cmd(volatile hba_port_t *port) {
  uint32_t cmd = port->cmd;
  if (cmd == 0xFFFFFFFFU) return;
  port->cmd = cmd & ~(HBA_PxCMD_ST | HBA_PxCMD_FRE);

  // Wait until FR and CR are cleared
  int timeout = 500000;
  while (timeout-- > 0) {
    uint32_t cur = port->cmd;
    if (cur == 0xFFFFFFFFU) break;
    if (!(cur & HBA_PxCMD_FR) && !(cur & HBA_PxCMD_CR))
      break;
    __asm__ volatile("pause");
  }
}

// --- Start command engine on a port ---
static void ahci_start_cmd(volatile hba_port_t *port) {
  int timeout = 500000;
  while ((port->cmd & HBA_PxCMD_CR) && timeout-- > 0) {
    if (port->cmd == 0xFFFFFFFFU) return;
    __asm__ volatile("pause");
  }

  port->cmd |= HBA_PxCMD_FRE;
  port->cmd |= HBA_PxCMD_ST;
}

// --- Initialize a port (allocate command list + FIS receive) ---
static int ahci_port_init(volatile hba_port_t *port, int portno) {
  ahci_stop_cmd(port);

  // Allocate command list (1KB aligned)
  uint32_t clb_phys = 0;
  void *clb = kmalloc_ap(1024, &clb_phys);
  if (!clb) return -1;
  memset(clb, 0, 1024);
  ahci_clflush_range(clb, 1024);
  ahci_port_clb[portno] = (hba_cmd_header_t *)clb;
  port->clb = clb_phys;
  port->clbu = 0;

  // Allocate FIS receive area (256 bytes aligned)
  uint32_t fb_phys = 0;
  void *fb = kmalloc_ap(256, &fb_phys);
  if (!fb) return -1;
  memset(fb, 0, 256);
  ahci_clflush_range(fb, 256);
  port->fb = fb_phys;
  port->fbu = 0;

  // Allocate command tables (one per command header, 32 total, 8 PRDT slots each)
  hba_cmd_header_t *cmd_hdr = ahci_port_clb[portno];
  for (int i = 0; i < 32; i++) {
    cmd_hdr[i].prdtl = 8;
    uint32_t ctba_phys = 0;
    void *ct = kmalloc_ap(256, &ctba_phys);
    if (!ct) return -1;
    memset(ct, 0, 256);
    ahci_clflush_range(ct, 256);
    ahci_port_ctbl[portno][i] = (hba_cmd_table_t *)ct;
    cmd_hdr[i].ctba = ctba_phys;
    cmd_hdr[i].ctbau = 0;
  }

  // Clear pending interrupts
  port->serr = 0xFFFFFFFFU;
  port->is = 0xFFFFFFFFU;

  ahci_start_cmd(port);

  char buf[16];
  print_serial("AHCI: Port ");
  k_itoa(portno, buf);
  print_serial(buf);
  print_serial(" initialized\n");
  return 0;
}

// --- Find a free command slot ---
static int ahci_find_cmdslot(volatile hba_port_t *port) {
  uint32_t slots = (port->sact | port->ci);
  for (int i = 0; i < 32; i++) {
    if (!(slots & (1U << i)))
      return i;
  }
  return -1;
}

// --- Read sectors via DMA (serialized & page-safe bounce buffer chunking) ---
int ahci_read_sectors(int portno, uint64_t lba, uint32_t count, void *buffer) {
  if (!ahci_hba || portno < 0 || portno >= 32 || !buffer || count == 0 ||
      !ahci_bounce_buf || !ahci_port_clb[portno]) {
    return -1;
  }

  volatile hba_port_t *port = &ahci_hba->ports[portno];
  uint8_t *dst = (uint8_t *)buffer;
  uint64_t cur_lba = lba;
  uint32_t rem = count;

  while (rem > 0) {
    uint32_t chunk = (rem > AHCI_BOUNCE_SECTORS) ? AHCI_BOUNCE_SECTORS : rem;

    if (spinlock_irq_acquire_timeout(&ahci_io_lock, 2000) != 0) {
      print_serial("AHCI: Read lock timeout\n");
      return -1;
    }

    port->is = 0xFFFFFFFFU; // Clear pending interrupt status
    int slot = ahci_find_cmdslot(port);
    if (slot < 0 || !ahci_port_ctbl[portno][slot]) {
      spinlock_irq_release(&ahci_io_lock);
      print_serial("AHCI: No free command slot\n");
      return -1;
    }

    hba_cmd_header_t *cmd_hdr = &ahci_port_clb[portno][slot];
    cmd_hdr->cfl = sizeof(fis_reg_h2d_t) / sizeof(uint32_t);
    cmd_hdr->w = 0; // Read
    cmd_hdr->prdtl = 1; // Single 4KB bounce buffer entry (<= 8 PRDT capacity)

    hba_cmd_table_t *cmd_tbl = ahci_port_ctbl[portno][slot];
    memset(cmd_tbl, 0, sizeof(hba_cmd_table_t));
    cmd_tbl->prdt_entry[0].dba = ahci_bounce_phys;
    cmd_tbl->prdt_entry[0].dbau = 0;
    cmd_tbl->prdt_entry[0].dbc = (chunk * 512U) - 1U;
    cmd_tbl->prdt_entry[0].i = 1;

    fis_reg_h2d_t *fis = (fis_reg_h2d_t *)(&cmd_tbl->cfis);
    fis->fis_type = FIS_TYPE_REG_H2D;
    fis->c = 1; // Command
    fis->command = ATA_CMD_READ_DMA_EX;
    fis->lba0 = (uint8_t)(cur_lba & 0xFFU);
    fis->lba1 = (uint8_t)((cur_lba >> 8) & 0xFFU);
    fis->lba2 = (uint8_t)((cur_lba >> 16) & 0xFFU);
    fis->device = 1 << 6; // LBA mode
    fis->lba3 = (uint8_t)((cur_lba >> 24) & 0xFFU);
    fis->lba4 = (uint8_t)((cur_lba >> 32) & 0xFFU);
    fis->lba5 = (uint8_t)((cur_lba >> 40) & 0xFFU);
    fis->countl = (uint8_t)(chunk & 0xFFU);
    fis->counth = (uint8_t)((chunk >> 8) & 0xFFU);

    ahci_clflush_range(cmd_tbl, sizeof(hba_cmd_table_t));
    ahci_clflush_range(cmd_hdr, sizeof(hba_cmd_header_t));
    ahci_clflush_range(ahci_bounce_buf, chunk * 512U);

    // Wait for port to be ready
    int timeout = 1000000;
    while ((port->tfd & (ATA_DEV_BUSY | ATA_DEV_DRQ)) && timeout-- > 0) {
      if (port->tfd == 0xFFFFFFFFU) break;
      __asm__ volatile("pause");
    }
    if (timeout <= 0 || port->tfd == 0xFFFFFFFFU) {
      spinlock_irq_release(&ahci_io_lock);
      print_serial("AHCI: Port busy timeout\n");
      return -1;
    }

    __asm__ volatile("sfence" : : : "memory");
    port->ci = (1U << slot);

    // Bounded completion wait with dead-HBA and taskfile error checks
    uint64_t poll_iters = 50000000ULL;
    while (poll_iters > 0) {
      uint32_t ci = port->ci;
      if (ci == 0xFFFFFFFFU || (port->is & HBA_PxIS_TFES)) {
        spinlock_irq_release(&ahci_io_lock);
        print_serial("AHCI: Read disk error\n");
        return -1;
      }
      if (!(ci & (1U << slot)))
        break;
      poll_iters--;
      __asm__ volatile("pause");
    }
    if (poll_iters == 0 || (port->is & HBA_PxIS_TFES)) {
      spinlock_irq_release(&ahci_io_lock);
      print_serial("AHCI: Read timeout/error\n");
      return -1;
    }

    __asm__ volatile("lfence" : : : "memory");
    ahci_clflush_range(ahci_bounce_buf, chunk * 512U);
    memcpy(dst, ahci_bounce_buf, chunk * 512U);
    spinlock_irq_release(&ahci_io_lock);

    cur_lba += chunk;
    dst += chunk * 512U;
    rem -= chunk;
  }

  return 0;
}

// --- Write sectors via DMA ---
int ahci_write_sectors(int portno, uint64_t lba, uint32_t count,
                       const void *buffer) {
  (void)portno; (void)lba; (void)count; (void)buffer;
  print_serial("AHCI: Physical write BLOCKED (Read-only disk protection active)\n");
  return -1; // Read-only mode
}

// --- Probe ports and init ---
static void probe_port(volatile hba_mem_t *hba) {
  uint32_t pi = hba->pi;
  for (int i = 0; i < 32; i++) {
    if (pi & (1U << i)) {
      // Spin up device and power on (SUD=bit 1, POD=bit 2)
      hba->ports[i].cmd |= 0x06;

      // Wait for device presence (det == 3)
      int timeout = 10000;
      while (timeout-- > 0) {
        if ((hba->ports[i].ssts & 0x0F) == 3)
          break;
        __asm__ volatile("pause");
      }

      if ((hba->ports[i].ssts & 0x0F) == 3) {
        // Wait for IPM active (ipm == 1)
        timeout = 10000;
        while (timeout-- > 0) {
          if (((hba->ports[i].ssts >> 8) & 0x0F) == 1)
            break;
          __asm__ volatile("pause");
        }
      }

      // Clear errors
      hba->ports[i].serr = 0xFFFFFFFFU;

      int dt = check_type(&hba->ports[i]);
      if (dt == AHCI_DEV_SATA) {
        char buf[16];
        print_serial("AHCI: SATA drive found on port ");
        k_itoa(i, buf);
        print_serial(buf);
        print_serial("\n");
        if (ahci_port_init(&hba->ports[i], i) == 0 && ahci_sata_port < 0)
          ahci_sata_port = i;
      } else if (dt == AHCI_DEV_SATAPI) {
        char buf[16];
        print_serial("AHCI: SATAPI drive found on port ");
        k_itoa(i, buf);
        print_serial(buf);
        print_serial("\n");
      } else {
        print_serial("AHCI: Unknown or missing device on port\n");
      }
    }
  }
}

// --- Public init ---
void ahci_init(uint32_t bar5) {
  print_serial("AHCI: Initializing controller...\n");

  if (bar5 == 0 || bar5 == 0xFFFFFFFFU) {
      print_serial("AHCI: BAR5 is invalid! Aborting.\n");
      return;
  }

  extern pml4_table_t *kernel_pml4;
  // Map 64KB for AHCI MMIO
  for (uint64_t offset = 0; offset < 0x10000; offset += 0x1000) {
      uint64_t p = (bar5 & ~0xFFFULL) + offset;
      page_t *pte = get_page(p, 1, kernel_pml4);
      if (pte) { pte->present = 1; pte->rw = 1; pte->user = 0; pte->pcd = 1; pte->pwt = 1; pte->frame = p >> 12; }
  }

  uint64_t cr3;
  __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
  __asm__ volatile("mov %0, %%cr3" : : "r"(cr3));

  ahci_hba = (volatile hba_mem_t *)(uintptr_t)bar5;

  // Enable AHCI mode first (per AHCI 1.3 spec before/around HBA reset)
  ahci_hba->ghc |= (1U << 31);

  // HBA Reset with timeout check
  ahci_hba->ghc |= 1U;
  int timeout = 1000000;
  while ((ahci_hba->ghc & 1U) && timeout-- > 0) {
    __asm__ volatile("pause");
  }
  if (timeout <= 0) {
    print_serial("AHCI: HBA reset timeout! Aborting.\n");
    return;
  }

  // Re-enable AHCI mode (polling mode, IE kept disabled)
  ahci_hba->ghc |= (1U << 31);

  if (!ahci_bounce_buf) {
    ahci_bounce_buf = (uint8_t *)kmalloc_ap(4096, &ahci_bounce_phys);
    if (!ahci_bounce_buf) {
      print_serial("AHCI: Failed to allocate DMA bounce buffer!\n");
      return;
    }
    memset(ahci_bounce_buf, 0, 4096);
  }

  probe_port(ahci_hba);

  if (ahci_sata_port >= 0) {
    print_serial("AHCI: Ready (read/write available)\n");
    // Register AHCI as storage backend (overrides ATA if present)
    disk_register_backend(STORAGE_AHCI, ahci_backend_read, ahci_backend_write);
  } else {
    print_serial("AHCI: No SATA drives found\n");
  }
}

int ahci_get_sata_port(void) { return ahci_sata_port; }

// --- Block device backend wrappers ---
// These adapt the AHCI port-based API to the generic disk interface

#define AHCI_SECTOR_SIZE 512

int ahci_backend_read(uint32_t lba, uint32_t count, uint8_t *buf) {
    if (ahci_sata_port < 0) return 0;
    int ret = ahci_read_sectors(ahci_sata_port, (uint64_t)lba, count, buf);
    return (ret == 0) ? 1 : 0; // ahci returns 0 on success, disk layer expects 1
}

int ahci_backend_write(uint32_t lba, uint32_t count, const uint8_t *buf) {
    if (ahci_sata_port < 0) return 0;
    int ret = ahci_write_sectors(ahci_sata_port, (uint64_t)lba, count, buf);
    return (ret == 0) ? 1 : 0; // ahci returns 0 on success, disk layer expects 1
}

void ahci_shutdown(void) {
    if (!ahci_hba || ahci_sata_port < 0 || ahci_sata_port >= 32) return;

    volatile hba_port_t *port = &ahci_hba->ports[ahci_sata_port];
    if (ahci_port_clb[ahci_sata_port] &&
        spinlock_irq_acquire_timeout(&ahci_io_lock, 1000) == 0) {
        port->is = 0xFFFFFFFFU;
        int slot = ahci_find_cmdslot(port);
        if (slot >= 0 && ahci_port_ctbl[ahci_sata_port][slot]) {
            hba_cmd_header_t *cmd_hdr = &ahci_port_clb[ahci_sata_port][slot];
            cmd_hdr->cfl = sizeof(fis_reg_h2d_t) / sizeof(uint32_t);
            cmd_hdr->w = 0;
            cmd_hdr->prdtl = 0;

            hba_cmd_table_t *cmd_tbl = ahci_port_ctbl[ahci_sata_port][slot];
            memset(cmd_tbl, 0, sizeof(hba_cmd_table_t));
            fis_reg_h2d_t *fis = (fis_reg_h2d_t *)(&cmd_tbl->cfis);
            fis->fis_type = FIS_TYPE_REG_H2D;
            fis->c = 1;
            fis->command = ATA_CMD_FLUSH_CACHE_EXT;
            fis->device = 1 << 6;

            ahci_clflush_range(cmd_tbl, sizeof(hba_cmd_table_t));
            ahci_clflush_range(cmd_hdr, sizeof(hba_cmd_header_t));

            int timeout = 500000;
            while ((port->tfd & (ATA_DEV_BUSY | ATA_DEV_DRQ)) && timeout-- > 0) {
                if (port->tfd == 0xFFFFFFFFU) break;
                __asm__ volatile("pause");
            }
            if (timeout > 0 && port->tfd != 0xFFFFFFFFU) {
                __asm__ volatile("sfence" : : : "memory");
                port->ci = (1U << slot);
                uint64_t poll_iters = 5000000ULL;
                while (poll_iters-- > 0) {
                    if (!(port->ci & (1U << slot)) || (port->is & HBA_PxIS_TFES))
                        break;
                    __asm__ volatile("pause");
                }
            }
        }
        spinlock_irq_release(&ahci_io_lock);
    }

    ahci_stop_cmd(port);
    ahci_sata_port = -1;
    print_serial("AHCI: Clean shutdown complete\n");
}
