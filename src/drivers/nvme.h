// nvme.h - NVMe SSD Driver for PureOS
// Minimal NVMe driver using polling mode (no interrupts)
// Based on NVMe specification 1.4

#ifndef NVME_H
#define NVME_H

#include <stdint.h>

// ===================== NVMe Controller Registers (MMIO at BAR0) =====================

typedef struct {
    uint64_t cap;       // 0x00 - Controller Capabilities
    uint32_t vs;        // 0x08 - Version
    uint32_t intms;     // 0x0C - Interrupt Mask Set
    uint32_t intmc;     // 0x10 - Interrupt Mask Clear
    uint32_t cc;        // 0x14 - Controller Configuration
    uint32_t reserved;  // 0x18
    uint32_t csts;      // 0x1C - Controller Status
    uint32_t nssr;      // 0x20 - NVM Subsystem Reset
    uint32_t aqa;       // 0x24 - Admin Queue Attributes
    uint64_t asq;       // 0x28 - Admin SQ Base Address
    uint64_t acq;       // 0x30 - Admin CQ Base Address
    // 0x38..0xFFF: reserved + controller-specific
    // 0x1000+: Doorbell registers (stride from CAP.DSTRD)
} __attribute__((packed)) nvme_regs_t;

// CAP register bit fields
#define NVME_CAP_MQES(cap)    ((uint16_t)((cap) & 0xFFFF))           // Max Queue Entries Supported (0-based)
#define NVME_CAP_TO(cap)      ((uint8_t)(((cap) >> 24) & 0xFF))     // Timeout (in 500ms units)
#define NVME_CAP_DSTRD(cap)   ((uint8_t)(((cap) >> 32) & 0xF))      // Doorbell Stride
#define NVME_CAP_MPSMIN(cap)  ((uint8_t)(((cap) >> 48) & 0xF))      // Min Memory Page Size (2^(12+MPSMIN))
#define NVME_CAP_MPSMAX(cap)  ((uint8_t)(((cap) >> 52) & 0xF))      // Max Memory Page Size

// CC register bit fields
#define NVME_CC_EN        (1 << 0)   // Enable
#define NVME_CC_CSS_NVM   (0 << 4)   // NVM Command Set
#define NVME_CC_MPS_SHIFT 7          // Memory Page Size shift
#define NVME_CC_IOSQES(n) ((n) << 16) // I/O SQ Entry Size (2^n)
#define NVME_CC_IOCQES(n) ((n) << 20) // I/O CQ Entry Size (2^n)
#define NVME_CC_SHN_NONE   (0 << 14)  // No shutdown notification
#define NVME_CC_SHN_NORMAL (1 << 14)  // Normal shutdown notification
#define NVME_CC_SHN_MASK   (3 << 14)  // Shutdown notification mask

// CSTS register
#define NVME_CSTS_RDY        (1 << 0) // Ready
#define NVME_CSTS_CFS        (1 << 1) // Controller Fatal Status
#define NVME_CSTS_SHST_MASK  (3 << 2) // Shutdown status mask
#define NVME_CSTS_SHST_CMPLT (2 << 2) // Shutdown processing complete

// ===================== Submission Queue Entry (64 bytes) =====================

typedef struct {
    // Command Dword 0
    uint8_t  opcode;
    uint8_t  fuse : 2;
    uint8_t  rsvd0 : 4;
    uint8_t  psdt : 2;
    uint16_t cid;        // Command ID

    // Command Dword 1
    uint32_t nsid;       // Namespace ID

    // Command Dwords 2-3
    uint64_t rsvd2;

    // Command Dwords 4-5: Metadata pointer
    uint64_t mptr;

    // Command Dwords 6-9: Data pointer (PRP or SGL)
    uint64_t prp1;       // PRP Entry 1
    uint64_t prp2;       // PRP Entry 2 (or PRP List pointer)

    // Command Dwords 10-15: Command-specific
    uint32_t cdw10;
    uint32_t cdw11;
    uint32_t cdw12;
    uint32_t cdw13;
    uint32_t cdw14;
    uint32_t cdw15;
} __attribute__((packed)) nvme_sq_entry_t;

// ===================== Completion Queue Entry (16 bytes) =====================

typedef struct {
    uint32_t cdw0;       // Command-specific
    uint32_t rsvd;
    uint16_t sq_head;    // SQ Head Pointer
    uint16_t sq_id;      // SQ Identifier
    uint16_t cid;        // Command ID
    uint16_t status;     // Status Field (bit 0 = phase tag)
} __attribute__((packed)) nvme_cq_entry_t;

// Status field: bit 0 is phase, bits 1-15 are status
#define NVME_CQ_PHASE(status)  ((status) & 1)
#define NVME_CQ_SC(status)     (((status) >> 1) & 0xFF)   // Status Code
#define NVME_CQ_SCT(status)    (((status) >> 9) & 0x7)    // Status Code Type

// ===================== Admin Command Opcodes =====================

#define NVME_ADMIN_DELETE_IO_SQ  0x00
#define NVME_ADMIN_CREATE_IO_SQ  0x01
#define NVME_ADMIN_DELETE_IO_CQ  0x04
#define NVME_ADMIN_CREATE_IO_CQ  0x05
#define NVME_ADMIN_IDENTIFY      0x06
#define NVME_ADMIN_SET_FEATURES  0x09
#define NVME_ADMIN_GET_FEATURES  0x0A

// ===================== NVM Command Opcodes =====================

#define NVME_NVM_CMD_FLUSH  0x00
#define NVME_NVM_CMD_WRITE  0x01
#define NVME_NVM_CMD_READ   0x02

// ===================== Identify CNS values =====================

#define NVME_IDENTIFY_CNS_NAMESPACE  0x00
#define NVME_IDENTIFY_CNS_CONTROLLER 0x01

// ===================== Identify Controller (partial) =====================

typedef struct {
    uint16_t vid;        // PCI Vendor ID
    uint16_t ssvid;      // PCI Subsystem Vendor ID
    char     sn[20];     // Serial Number
    char     mn[40];     // Model Number
    char     fr[8];      // Firmware Revision
    uint8_t  rab;        // Recommended Arbitration Burst
    uint8_t  ieee[3];    // IEEE OUI Identifier
    uint8_t  cmic;       // Controller Multi-Path I/O
    uint8_t  mdts;       // Maximum Data Transfer Size
    uint16_t cntlid;     // Controller ID
    uint32_t ver;        // Version
    uint8_t  rsvd[172];  // Skip to offset 256
    // ... more fields we don't need
    uint8_t  padding[3840]; // Total 4096 bytes
} __attribute__((packed)) nvme_id_ctrl_t;

// ===================== Identify Namespace (partial) =====================

typedef struct {
    uint64_t nsze;       // Namespace Size (in logical blocks)
    uint64_t ncap;       // Namespace Capacity
    uint64_t nuse;       // Namespace Utilization
    uint8_t  nsfeat;     // Namespace Features
    uint8_t  nlbaf;      // Number of LBA Formats (0-based)
    uint8_t  flbas;      // Formatted LBA Size (bits 3:0 = format index)
    uint8_t  mc;         // Metadata Capabilities
    uint8_t  dpc;        // End-to-end Data Protection Capabilities
    uint8_t  dps;        // End-to-end Data Protection Type Settings
    uint8_t  nmic;
    uint8_t  rescap;
    uint8_t  fpi;
    uint8_t  dlfeat;
    uint8_t  rsvd[94];   // Skip to offset 128

    // LBA Format descriptors (at offset 128, 4 bytes each, up to 16)
    struct {
        uint16_t ms;     // Metadata Size
        uint8_t  lbads;  // LBA Data Size (2^n bytes)
        uint8_t  rp;     // Relative Performance
    } lbaf[16];

    uint8_t  padding[3904]; // Total 4096 bytes
} __attribute__((packed)) nvme_id_ns_t;

// ===================== Public API =====================

// Initialize NVMe controller found at given PCI location
void nvme_init(uint8_t bus, uint8_t slot, uint8_t func);

// Read/write sectors (registered as disk backend)
int nvme_read_sectors(uint32_t lba, uint32_t count, uint8_t *buffer);
int nvme_write_sectors(uint32_t lba, uint32_t count, const uint8_t *buffer);

// Check if NVMe is detected and operational
int nvme_is_available(void);

// Flush NVMe caches and perform clean NVMe CC.SHN normal shutdown
void nvme_shutdown(void);

#endif // NVME_H
