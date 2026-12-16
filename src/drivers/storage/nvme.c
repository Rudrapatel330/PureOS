// nvme.c - NVMe SSD Driver for PureOS
// Minimal polling-based NVMe driver following the NVMe 1.4 specification.
// Uses PRP (Physical Region Pages) for data transfers.
//
// Flow: PCI detect -> map BAR0 -> disable ctrl -> create admin queues ->
//       enable ctrl -> identify ctrl/ns -> create I/O queues -> ready

#include "nvme.h"
#include "disk.h"
#include "../bus/pci.h"
#include "../bus/ports.h"
#include "../../kernel/mm/heap.h"
#include "../../kernel/string.h"
#include "../../kernel/mm/paging.h"
#include "../../kernel/sched/spinlock.h"
#include <stdint.h>

extern void print_serial(const char *str);
extern void k_itoa(int n, char *s);
extern void k_itoa_hex(uint32_t n, char *s);

// ===================== Driver State =====================

static volatile nvme_regs_t *nvme_regs = 0;  // MMIO base
static int nvme_available = 0;               // 1 if init succeeded
static uint32_t nvme_ns_block_size = 512;    // Bytes per LBA
static uint64_t nvme_ns_blocks = 0;          // Total LBA count
static uint32_t nvme_doorbell_stride = 0;    // In bytes (4 << CAP.DSTRD)
static uint32_t nvme_max_transfer_blocks = 0; // Max blocks per command
static uint16_t nvme_admin_qsize = 16;
static uint16_t nvme_io_qsize = 64;

// Admin Queue
#define NVME_ADMIN_QUEUE_SIZE 16  // Entries (keep small)
static volatile nvme_sq_entry_t *admin_sq = 0;
static volatile nvme_cq_entry_t *admin_cq = 0;
static uint32_t admin_sq_phys = 0;
static uint32_t admin_cq_phys = 0;
static uint16_t admin_sq_tail = 0;
static uint16_t admin_cq_head = 0;
static uint8_t  admin_cq_phase = 1;
static uint16_t admin_cmd_id = 0;

// I/O Queue (queue ID 1)
#define NVME_IO_QUEUE_SIZE 64  // Entries
static volatile nvme_sq_entry_t *io_sq = 0;
static volatile nvme_cq_entry_t *io_cq = 0;
static uint32_t io_sq_phys = 0;
static uint32_t io_cq_phys = 0;
static uint16_t io_sq_tail = 0;
static uint16_t io_cq_head = 0;
static uint8_t  io_cq_phase = 1;
static uint16_t io_cmd_id = 0;
static spinlock_irq_t nvme_io_lock = {{0}, 0};  // IRQ-safe lock for I/O queue

// Bounce buffer for DMA (physically contiguous)
static uint8_t *nvme_bounce_buf = 0;
static uint32_t nvme_bounce_phys = 0;

// ===================== Helpers =====================

static void nvme_log(const char *msg) {
    print_serial("NVMe: ");
    print_serial(msg);
}

static void nvme_log_hex(const char *prefix, uint32_t val) {
    char buf[16];
    print_serial("NVMe: ");
    print_serial(prefix);
    k_itoa_hex(val, buf);
    print_serial(buf);
    print_serial("\n");
}

// Get doorbell register address
// SQ y Tail Doorbell: 0x1000 + (2y * stride)
// CQ y Head Doorbell: 0x1000 + ((2y+1) * stride)
static volatile uint32_t *nvme_sq_doorbell(uint16_t qid) {
    uintptr_t base = (uintptr_t)nvme_regs;
    return (volatile uint32_t *)(base + 0x1000 + (2 * qid * nvme_doorbell_stride));
}

static volatile uint32_t *nvme_cq_doorbell(uint16_t qid) {
    uintptr_t base = (uintptr_t)nvme_regs;
    return (volatile uint32_t *)(base + 0x1000 + ((2 * qid + 1) * nvme_doorbell_stride));
}

// Simple delay for controller timeouts
static void nvme_delay(void) {
    for (volatile int i = 0; i < 10000; i++) ;
}

// Flush a cache line so DMA-visible memory isn't stale for the controller
// or the CPU. The bounce buffer and completion queues live in write-back
// cacheable RAM; without cache maintenance the CPU/device can read stale
// data, which shows up as timeouts or corruption once the system is under
// load.
static void nvme_clflush(void *addr) {
    __asm__ volatile("clflush (%0)" : : "r"(addr) : "memory");
}

// Flush a byte range (cache-line granular) so DMA reads/writes see real RAM.
static void nvme_clflush_range(void *addr, uint32_t bytes) {
    uintptr_t p = (uintptr_t)addr;
    uintptr_t end = p + bytes;
    p &= ~(uintptr_t)63;
    while (p < end) {
        nvme_clflush((void *)p);
        p += 64;
    }
}

// Ensure the just-written SQ entry is visible before we ring the doorbell.
// The NVMe spec requires the submission queue entry to be written to memory
// before the tail doorbell is rung (store ordering).
static void nvme_sq_mem_fence(void) {
    __asm__ volatile("sfence" : : : "memory");
}

// Ensure we actually read the completion the controller DMA'd into the CQ
// (load ordering) before consuming it.
static void nvme_cq_mem_fence(void) {
    __asm__ volatile("lfence" : : : "memory");
}

// Read the TSC once. Used for a bounded poll deadline so a wedged controller
// degrades to a recoverable error instead of a multi-CPU IRQ-off freeze.
static uint64_t nvme_tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

extern uint64_t get_tsc_freq_ms(void);

// Bounded spin on the completion queue. Returns 0 on success, -1 on timeout.
// On timeout it drains any late completion and re-syncs the head/phase state
// so the queue does not desync and corrupt every later I/O.
static int nvme_io_poll_bounded(uint32_t timeout_ms, uint16_t expected_cid) {
    uint64_t max_iters = (uint64_t)timeout_ms * 200000ULL;
    uint64_t iters = 0;
    for (;;) {
        nvme_clflush((void*)&io_cq[io_cq_head]);
        nvme_cq_mem_fence();
        uint16_t status = io_cq[io_cq_head].status;
        if (NVME_CQ_PHASE(status) == io_cq_phase) {
            uint16_t cid = io_cq[io_cq_head].cid;
            int success = (NVME_CQ_SC(status) == 0) && (cid == expected_cid);
            if (cid != expected_cid) {
                nvme_log_hex("I/O CID mismatch got=0x", cid);
            } else if (NVME_CQ_SC(status) != 0) {
                nvme_log_hex("I/O error SC=0x", NVME_CQ_SC(status));
            }
            io_cq_head = (io_cq_head + 1) % nvme_io_qsize;
            if (io_cq_head == 0)
                io_cq_phase ^= 1;
            *nvme_cq_doorbell(1) = io_cq_head;
            return success ? 0 : -1;
        }
        if (++iters > max_iters)
            break;
        __asm__ volatile("pause");
    }

    // Timeout: resync by draining every completion the controller may have
    // posted (including the one we missed), then restart phase tracking.
    int drained = 0;
    for (int i = 0; i < nvme_io_qsize; i++) {
        nvme_clflush((void*)&io_cq[io_cq_head]);
        nvme_cq_mem_fence();
        uint16_t status = io_cq[io_cq_head].status;
        if (NVME_CQ_PHASE(status) != io_cq_phase)
            break;
        io_cq_head = (io_cq_head + 1) % nvme_io_qsize;
        if (io_cq_head == 0)
            io_cq_phase ^= 1;
        drained++;
    }
    *nvme_cq_doorbell(1) = io_cq_head;
    nvme_log("I/O command timeout!\n");
    if (drained)
        nvme_log("  (resynced CQ)\n");
    return -1;
}

// Convert virtual address to physical (identity or kernel offset mapping)
static uint32_t virt_to_phys(void *vaddr) {
    uintptr_t v = (uintptr_t)vaddr;
    // PureOS uses identity mapping or high-kernel mapping at 0xC0000000
    if (v >= 0xC0000000ULL) {
        return (uint32_t)(v - 0xC0000000ULL);
    }
    return (uint32_t)v;
}

// ===================== Admin Queue Operations =====================

static int nvme_admin_submit(nvme_sq_entry_t *cmd) {
    // Copy command to admin SQ at tail position
    memcpy((void*)&admin_sq[admin_sq_tail], cmd, sizeof(nvme_sq_entry_t));
    nvme_clflush_range((void*)&admin_sq[admin_sq_tail], sizeof(nvme_sq_entry_t));

    // Make sure the command is visible to the controller before ringing the
    // doorbell (spec requires the SQ entry to be posted before the tail write).
    nvme_sq_mem_fence();

    // Advance tail and ring doorbell
    admin_sq_tail = (admin_sq_tail + 1) % nvme_admin_qsize;
    *nvme_sq_doorbell(0) = admin_sq_tail;

    return 0;
}

static int nvme_admin_poll(uint16_t expected_cid, nvme_cq_entry_t *result) {
    uint64_t max_iters = 5000000ULL; // ~0.5s in VBox
    uint64_t iters = 0;
    while (1) {
        if (++iters > max_iters) {
            break;
        }

        if ((iters % 1000000) == 0) {
            print_serial("NVMe Admin Poll tick...\n");
        }

        nvme_clflush((void*)&admin_cq[admin_cq_head]);
        nvme_cq_mem_fence();
        uint16_t status = admin_cq[admin_cq_head].status;
        if (NVME_CQ_PHASE(status) == admin_cq_phase) {
            uint16_t cid = admin_cq[admin_cq_head].cid;
            // Got completion
            if (result) {
                memcpy(result, (void *)&admin_cq[admin_cq_head], sizeof(nvme_cq_entry_t));
            }

            // Check for error or CID mismatch
            if (cid != expected_cid) {
                nvme_log_hex("Admin CID mismatch got=0x", cid);
            } else if (NVME_CQ_SC(status) != 0) {
                nvme_log_hex("Admin command error SC=0x", NVME_CQ_SC(status));
                nvme_log_hex("  SCT=0x", NVME_CQ_SCT(status));
            }

            // Advance CQ head
            admin_cq_head = (admin_cq_head + 1) % nvme_admin_qsize;
            if (admin_cq_head == 0)
                admin_cq_phase ^= 1;

            // Update CQ doorbell
            *nvme_cq_doorbell(0) = admin_cq_head;

            return (cid == expected_cid && NVME_CQ_SC(status) == 0) ? 0 : -1;
        }
        __asm__ volatile("pause");
    }

    nvme_log("Admin command timeout!\n");
    return -1;
}

// Submit admin command and wait for completion
static int nvme_admin_cmd(nvme_sq_entry_t *cmd, nvme_cq_entry_t *result) {
    uint16_t cid = admin_cmd_id++;
    cmd->cid = cid;
    nvme_admin_submit(cmd);
    return nvme_admin_poll(cid, result);
}

// ===================== I/O Queue Operations =====================

static int nvme_io_submit(nvme_sq_entry_t *cmd) {
    memcpy((void*)&io_sq[io_sq_tail], cmd, sizeof(nvme_sq_entry_t));
    nvme_clflush_range((void*)&io_sq[io_sq_tail], sizeof(nvme_sq_entry_t));

    // Ensure the command is visible to the controller before ringing the
    // doorbell. Without this, under load the controller can read a stale
    // (zeroed) entry and never complete the command.
    nvme_sq_mem_fence();

    io_sq_tail = (io_sq_tail + 1) % nvme_io_qsize;
    *nvme_sq_doorbell(1) = io_sq_tail;
    return 0;
}

// Bounded poll that resyncs the CQ on timeout. Kept as a thin wrapper so the
// read/write loops stay readable. Short timeout keeps the IRQ-off stall small
// when the controller wedges; disk.c demotes to ATA after 3 consecutive misses.
static int nvme_io_poll(uint16_t expected_cid) {
    return nvme_io_poll_bounded(250, expected_cid);
}

// ===================== NVMe Initialization =====================

void nvme_init(uint8_t bus, uint8_t slot, uint8_t func) {
    nvme_log("Initializing controller...\n");

    uint16_t vendor = pci_config_read_word(bus, slot, func, 0x00);
    if (vendor == 0x80ee) {
        print_serial("NVMe: VirtualBox NVMe controller detected. This controller is known to be unreliable. Failing fast.\n");
        return; // Quick fail path
    }

    // Step 1: Decode BAR0 (64-bit MMIO) via safe PCI helper
    uint64_t mmio_base = 0;
    int bar0_io = 0, bar0_64 = 0;
    if (pci_decode_bar(bus, slot, func, 0, &mmio_base, &bar0_io, &bar0_64) != 0 ||
        bar0_io || mmio_base == 0) {
        nvme_log("ERROR: Invalid or I/O BAR0! Aborting.\n");
        return;
    }

    extern pml4_table_t *kernel_pml4;
    // Map 64KB for NVMe MMIO
    for (uint64_t offset = 0; offset < 0x10000; offset += 0x1000) {
        uint64_t p = (mmio_base & ~0xFFFULL) + offset;
        page_t *pte = get_page(p, 1, kernel_pml4);
        if (pte) { pte->present = 1; pte->rw = 1; pte->user = 0; pte->pcd = 1; pte->pwt = 1; pte->frame = p >> 12; }
    }

    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    __asm__ volatile("mov %0, %%cr3" : : "r"(cr3));

    nvme_log_hex("BAR0 MMIO base=0x", (uint32_t)mmio_base);

    // Enable Bus Mastering + Memory Space
    uint16_t cmd_reg = pci_config_read_word(bus, slot, func, 0x04);
    cmd_reg |= 0x0406; // Bit 1 (Memory Space) + Bit 2 (Bus Master) + Bit 10 (INTx Disable)
    extern void pci_config_write_word(uint8_t, uint8_t, uint8_t, uint8_t, uint16_t);
    pci_config_write_word(bus, slot, func, 0x04, cmd_reg);

    // Map MMIO registers (identity mapped on PureOS for low addresses)
    nvme_regs = (volatile nvme_regs_t *)(uintptr_t)mmio_base;

    // Step 2: Read capabilities & clamp queue depths
    uint64_t cap = nvme_regs->cap;
    uint32_t mqes = (uint32_t)NVME_CAP_MQES(cap) + 1U;  // Max queue entries (1-based)
    uint8_t timeout_500ms = NVME_CAP_TO(cap);
    nvme_doorbell_stride = 4U << NVME_CAP_DSTRD(cap);
    if (mqes < 2U) {
        nvme_log("ERROR: Invalid CAP.MQES < 2\n");
        return;
    }
    nvme_admin_qsize = (mqes < NVME_ADMIN_QUEUE_SIZE) ? (uint16_t)mqes : NVME_ADMIN_QUEUE_SIZE;
    nvme_io_qsize = (mqes < NVME_IO_QUEUE_SIZE) ? (uint16_t)mqes : NVME_IO_QUEUE_SIZE;

    nvme_log_hex("CAP MQES=", mqes);
    nvme_log_hex("CAP Doorbell Stride=", nvme_doorbell_stride);
    nvme_log_hex("Version=0x", nvme_regs->vs);

    // Step 3: Disable controller
    nvme_regs->cc &= ~NVME_CC_EN;

    // Wait for CSTS.RDY = 0
    int timeout = timeout_500ms * 1000000;
    if (timeout == 0) timeout = 5000000;
    while ((nvme_regs->csts & NVME_CSTS_RDY) && timeout-- > 0) {
        nvme_delay();
    }
    if (timeout <= 0) {
        nvme_log("ERROR: Controller disable timeout!\n");
        return;
    }
    nvme_log("Controller disabled\n");

    // Step 4: Allocate Admin Queues (page-aligned)
    admin_sq = (volatile nvme_sq_entry_t *)kmalloc_ap(
        NVME_ADMIN_QUEUE_SIZE * sizeof(nvme_sq_entry_t), &admin_sq_phys);
    admin_cq = (volatile nvme_cq_entry_t *)kmalloc_ap(
        NVME_ADMIN_QUEUE_SIZE * sizeof(nvme_cq_entry_t), &admin_cq_phys);

    if (!admin_sq || !admin_cq) {
        nvme_log("ERROR: Failed to allocate admin queues!\n");
        return;
    }

    memset((void*)admin_sq, 0, NVME_ADMIN_QUEUE_SIZE * sizeof(nvme_sq_entry_t));
    memset((void*)admin_cq, 0, NVME_ADMIN_QUEUE_SIZE * sizeof(nvme_cq_entry_t));
    nvme_clflush_range((void*)admin_sq, NVME_ADMIN_QUEUE_SIZE * sizeof(nvme_sq_entry_t));
    nvme_clflush_range((void*)admin_cq, NVME_ADMIN_QUEUE_SIZE * sizeof(nvme_cq_entry_t));

    admin_sq_tail = 0;
    admin_cq_head = 0;
    admin_cq_phase = 1;
    admin_cmd_id = 0;

    // Step 5: Configure admin queue attributes
    // AQA: bits 27:16 = ACQS (CQ size - 1), bits 11:0 = ASQS (SQ size - 1)
    nvme_regs->aqa = (((uint32_t)nvme_admin_qsize - 1U) << 16) |
                     ((uint32_t)nvme_admin_qsize - 1U);

    // Set Admin SQ and CQ base addresses
    nvme_regs->asq = (uint64_t)admin_sq_phys;
    nvme_regs->acq = (uint64_t)admin_cq_phys;

    nvme_log_hex("Admin SQ phys=0x", admin_sq_phys);
    nvme_log_hex("Admin CQ phys=0x", admin_cq_phys);

    // Step 6: Configure and enable controller
    // CC: MPS=0 (4KB pages), CSS=0 (NVM), IOSQES=6 (64B), IOCQES=4 (16B)
    uint32_t cc = 0;
    cc |= NVME_CC_CSS_NVM;                   // NVM Command Set
    cc |= (0 << NVME_CC_MPS_SHIFT);          // Page size = 4KB (2^(12+0))
    cc |= NVME_CC_IOSQES(6);                 // SQ entry = 64 bytes (2^6)
    cc |= NVME_CC_IOCQES(4);                 // CQ entry = 16 bytes (2^4)
    cc |= NVME_CC_EN;                         // Enable

    nvme_regs->cc = cc;

    // Wait for CSTS.RDY = 1
    timeout = timeout_500ms * 1000000;
    if (timeout == 0) timeout = 5000000;
    while (!(nvme_regs->csts & NVME_CSTS_RDY) && timeout-- > 0) {
        nvme_delay();
    }
    if (timeout <= 0) {
        nvme_log("ERROR: Controller enable timeout!\n");
        return;
    }
    if (nvme_regs->csts & NVME_CSTS_CFS) {
        nvme_log("ERROR: Controller fatal status!\n");
        return;
    }
    nvme_log("Controller enabled and ready\n");

    // Step 7: Identify Controller
    uint32_t id_ctrl_phys;
    nvme_id_ctrl_t *id_ctrl = (nvme_id_ctrl_t *)kmalloc_ap(4096, &id_ctrl_phys);
    if (!id_ctrl) {
        nvme_log("ERROR: Failed to allocate Identify buffer!\n");
        return;
    }
    memset(id_ctrl, 0, 4096);
    nvme_clflush_range(id_ctrl, 4096);

    {
        nvme_sq_entry_t cmd;
        memset(&cmd, 0, sizeof(cmd));
        cmd.opcode = NVME_ADMIN_IDENTIFY;
        cmd.nsid = 0;
        cmd.prp1 = (uint64_t)id_ctrl_phys;
        cmd.prp2 = 0;
        cmd.cdw10 = NVME_IDENTIFY_CNS_CONTROLLER;

        if (nvme_admin_cmd(&cmd, 0) != 0) {
            nvme_log("ERROR: Identify Controller failed!\n");
            return;
        }
    }
    nvme_clflush_range(id_ctrl, 4096);

    // Print controller info
    {
        char sn[21], mn[41];
        memcpy(sn, id_ctrl->sn, 20); sn[20] = 0;
        memcpy(mn, id_ctrl->mn, 40); mn[40] = 0;

        // Trim trailing spaces
        for (int i = 19; i >= 0 && sn[i] == ' '; i--) sn[i] = 0;
        for (int i = 39; i >= 0 && mn[i] == ' '; i--) mn[i] = 0;

        nvme_log("Controller: ");
        print_serial(mn);
        print_serial(" SN=");
        print_serial(sn);
        print_serial("\n");

        // MDTS (max data transfer size in units of minimum page size)
        if (id_ctrl->mdts > 0) {
            nvme_max_transfer_blocks = (1 << id_ctrl->mdts) * (4096 / 512);
        } else {
            nvme_max_transfer_blocks = 256; // Default: 128KB
        }
        nvme_log_hex("MDTS (max blocks per cmd)=", nvme_max_transfer_blocks);
    }
    // Note: id_ctrl was allocated via kmalloc_ap (page-aligned pointer) — do NOT kfree it

    // Step 8: Identify Namespace 1
    nvme_log("Step 8: Allocate Identify Namespace 1 buffer\n");
    uint32_t id_ns_phys;
    nvme_id_ns_t *id_ns = (nvme_id_ns_t *)kmalloc_ap(4096, &id_ns_phys);
    if (!id_ns) {
        nvme_log("ERROR: Failed to allocate NS Identify buffer!\n");
        return;
    }
    nvme_log("Memsetting NS Identify buffer\n");
    memset(id_ns, 0, 4096);
    nvme_clflush_range(id_ns, 4096);

    nvme_log("Submitting Identify Namespace 1 admin command\n");
    {
        nvme_sq_entry_t cmd;
        memset(&cmd, 0, sizeof(cmd));
        cmd.opcode = NVME_ADMIN_IDENTIFY;
        cmd.nsid = 1;  // Namespace 1
        cmd.prp1 = (uint64_t)id_ns_phys;
        cmd.prp2 = 0;
        cmd.cdw10 = NVME_IDENTIFY_CNS_NAMESPACE;

        if (nvme_admin_cmd(&cmd, 0) != 0) {
            nvme_log("ERROR: Identify Namespace 1 failed!\n");
            return;
        }
    }
    nvme_log("Identify Namespace 1 successful, flushing cache\n");
    nvme_clflush_range(id_ns, 4096);


    // Get block size from LBA format with strict shift & index validation
    uint8_t flbas_idx = id_ns->flbas & 0x0F;
    if (flbas_idx > id_ns->nlbaf) {
        nvme_log("ERROR: Identify NS FLBAS index out of range!\n");
        return;
    }
    uint8_t lba_shift = id_ns->lbaf[flbas_idx].lbads;
    if (lba_shift < 9 || lba_shift > 12) {
        nvme_log("ERROR: Unsupported LBA block shift!\n");
        return;
    }
    nvme_ns_block_size = (1U << lba_shift);
    nvme_ns_blocks = id_ns->nsze;

    {
        char buf[16];
        nvme_log("Namespace 1: ");
        uint64_t capacity_mb = ((uint64_t)nvme_ns_blocks * nvme_ns_block_size) / 1048576;
        k_itoa((int)capacity_mb, buf);
        print_serial(buf);
        print_serial(" MB, block size=");
        k_itoa(nvme_ns_block_size, buf);
        print_serial(buf);
        print_serial(" bytes\n");
    }
    // Note: id_ns was allocated via kmalloc_ap (page-aligned pointer) — do NOT kfree it

    // Step 9: Create I/O Completion Queue (QID=1)
    io_cq = (volatile nvme_cq_entry_t *)kmalloc_ap(
        NVME_IO_QUEUE_SIZE * sizeof(nvme_cq_entry_t), &io_cq_phys);
    if (!io_cq) {
        nvme_log("ERROR: Failed to allocate I/O CQ!\n");
        return;
    }
    memset((void*)io_cq, 0, NVME_IO_QUEUE_SIZE * sizeof(nvme_cq_entry_t));
    nvme_clflush_range((void*)io_cq, NVME_IO_QUEUE_SIZE * sizeof(nvme_cq_entry_t));
    io_cq_head = 0;
    io_cq_phase = 1;

    {
        nvme_sq_entry_t cmd;
        memset(&cmd, 0, sizeof(cmd));
        cmd.opcode = NVME_ADMIN_CREATE_IO_CQ;
        cmd.prp1 = (uint64_t)io_cq_phys;
        cmd.cdw10 = (((uint32_t)nvme_io_qsize - 1U) << 16) | 1U; // Size | QID=1
        cmd.cdw11 = 1; // Physically Contiguous

        if (nvme_admin_cmd(&cmd, 0) != 0) {
            nvme_log("ERROR: Create I/O CQ failed!\n");
            return;
        }
    }
    nvme_log("I/O Completion Queue created (QID=1)\n");

    // Step 10: Create I/O Submission Queue (QID=1, linked to CQ 1)
    nvme_log("Allocating I/O SQ memory...\n");
    io_sq = (volatile nvme_sq_entry_t *)kmalloc_ap(
        NVME_IO_QUEUE_SIZE * sizeof(nvme_sq_entry_t), &io_sq_phys);
    if (!io_sq) {
        nvme_log("ERROR: Failed to allocate I/O SQ!\n");
        return;
    }
    memset((void*)io_sq, 0, NVME_IO_QUEUE_SIZE * sizeof(nvme_sq_entry_t));
    nvme_clflush_range((void*)io_sq, NVME_IO_QUEUE_SIZE * sizeof(nvme_sq_entry_t));
    io_sq_tail = 0;
    io_cmd_id = 0;

    nvme_log("Submitting Create I/O SQ command...\n");
    {
        nvme_sq_entry_t cmd;
        memset(&cmd, 0, sizeof(cmd));
        cmd.opcode = NVME_ADMIN_CREATE_IO_SQ;
        cmd.prp1 = (uint64_t)io_sq_phys;
        cmd.cdw10 = (((uint32_t)nvme_io_qsize - 1U) << 16) | 1U; // Size | QID=1
        cmd.cdw11 = (1 << 16) | 1; // CQID=1 | Physically Contiguous

        if (nvme_admin_cmd(&cmd, 0) != 0) {
            nvme_log("ERROR: Create I/O SQ failed!\n");
            return;
        }
    }
    nvme_log("I/O Submission Queue created (QID=1)\n");

    // Allocate bounce buffer
    nvme_bounce_buf = (uint8_t *)kmalloc_ap(4096, &nvme_bounce_phys);
    if (!nvme_bounce_buf) {
        nvme_log("ERROR: Failed to allocate bounce buffer!\n");
        return;
    }

    // Step 11: Mark driver as ready and register with block device layer
    nvme_available = 1;
    nvme_log("Driver initialization complete!\n");
    disk_register_backend(STORAGE_NVME, nvme_read_sectors, nvme_write_sectors);
}

// ===================== I/O Operations =====================

int nvme_read_sectors(uint32_t lba, uint32_t count, uint8_t *buffer) {
    if (!nvme_available || !io_sq || !io_cq || !nvme_bounce_buf || !buffer) return 0;
    if (count == 0) return 1;
    if (nvme_ns_blocks > 0 &&
        ((uint64_t)lba > nvme_ns_blocks || (uint64_t)count > (nvme_ns_blocks - (uint64_t)lba))) {
        nvme_log("Read: LBA out of bounds!\n");
        return 0;
    }

    // Use bounce buffer to avoid physical memory fragmentation issues.
    // Max chunk size is 4KB (1 page). Lock per-chunk to keep IRQ-off window tiny.
    uint32_t max_blocks = (nvme_ns_block_size > 0) ? (4096U / nvme_ns_block_size) : 1U;
    if (max_blocks == 0) max_blocks = 1;
    if (nvme_max_transfer_blocks > 0 && max_blocks > nvme_max_transfer_blocks) {
        max_blocks = nvme_max_transfer_blocks;
    }

    while (count > 0) {
        uint32_t chunk = (count > max_blocks) ? max_blocks : count;

        if (spinlock_irq_acquire_timeout(&nvme_io_lock, 2000) != 0) {
            nvme_log("Read: I/O lock timeout!\n");
            return 0;
        }

        // Invalidate the bounce buffer's cache lines before the controller
        // DMA-writes it, so the CPU cannot later consume stale pre-DMA data.
        nvme_clflush_range(nvme_bounce_buf, 4096);

        // Build NVM Read command
        uint16_t expected_cid = io_cmd_id++;
        nvme_sq_entry_t cmd;
        memset(&cmd, 0, sizeof(cmd));
        cmd.opcode = NVME_NVM_CMD_READ;
        cmd.cid = expected_cid;
        cmd.nsid = 1;
        cmd.prp1 = (uint64_t)nvme_bounce_phys;
        cmd.prp2 = 0;

        cmd.cdw10 = lba & 0xFFFFFFFF;        // Starting LBA (low 32)
        cmd.cdw11 = 0;                         // Starting LBA (high 32)
        cmd.cdw12 = (chunk - 1) & 0xFFFF;     // Number of blocks (0-based)

        // Submit and wait
        nvme_io_submit(&cmd);
        if (nvme_io_poll(expected_cid) != 0) {
            spinlock_irq_release(&nvme_io_lock);
            nvme_log("Read failed!\n");
            return 0;
        }

        // Discard stale CPU cache lines holding pre-DMA data, then copy the
        // fresh DMA result to the caller's buffer while still locked.
        nvme_clflush_range(nvme_bounce_buf, 4096);
        memcpy(buffer, nvme_bounce_buf, chunk * nvme_ns_block_size);

        spinlock_irq_release(&nvme_io_lock);

        lba += chunk;
        count -= chunk;
        buffer += chunk * nvme_ns_block_size;
    }

    return 1; // Success
}

int nvme_write_sectors(uint32_t lba, uint32_t count, const uint8_t *buffer) {
    (void)lba; (void)count; (void)buffer;
    print_serial("NVME: Physical write BLOCKED (Read-only disk protection active)\n");
    return 0; // Read-only mode
}

int nvme_is_available(void) {
    return nvme_available;
}

void nvme_shutdown(void) {
    if (!nvme_available || !nvme_regs) return;

    // 1. Issue NVM FLUSH command on I/O queue (if active)
    if (io_sq && io_cq) {
        if (spinlock_irq_acquire_timeout(&nvme_io_lock, 2000) == 0) {
            uint16_t cid = io_cmd_id++;
            nvme_sq_entry_t cmd;
            memset(&cmd, 0, sizeof(cmd));
            cmd.opcode = 0x00; // NVME_CMD_FLUSH
            cmd.cid = cid;
            cmd.nsid = 1;
            nvme_io_submit(&cmd);
            (void)nvme_io_poll_bounded(500, cid);
            spinlock_irq_release(&nvme_io_lock);
        }
    }

    // 2. Signal Normal Shutdown Notification (CC.SHN = 01b) per NVMe spec 7.6.2
    uint32_t cc = nvme_regs->cc;
    cc &= ~NVME_CC_SHN_MASK;
    cc |= NVME_CC_SHN_NORMAL;
    nvme_regs->cc = cc;

    // 3. Poll CSTS.SHST == 10b (Shutdown processing complete) with bounded wait
    uint64_t iters = 0;
    while (((nvme_regs->csts & NVME_CSTS_SHST_MASK) != NVME_CSTS_SHST_CMPLT) &&
           iters < 50000000ULL) {
        if (nvme_regs->csts == 0xFFFFFFFFU) break;
        __asm__ volatile("pause");
        iters++;
    }

    nvme_available = 0;
    print_serial("NVMe: Clean shutdown complete\n");
}
