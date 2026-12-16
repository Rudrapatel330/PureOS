#include "acpi.h"
#include "../drivers/ahci.h"
#include "../drivers/i2c_hid.h"
#include "../drivers/nvme.h"
#include "../drivers/pci.h"
#include "../drivers/ports.h"
#include "../drivers/sound/hda.h"
#include "../fs/page_cache.h"
#include "acpica_clean/source/include/acpi.h"
#include "bootlog.h"
#include "hal/apic.h"
#include "hal/smp.h"
#include "memory.h"
#include "string.h"

extern void rust_xhci_shutdown(void);


extern void print_serial(const char *);
extern void k_itoa(int n, char *s);
extern void k_itoa_hex(uint32_t n, char *s);

cpu_info_t cpus[MAX_CPUS];
int num_cpus = 0;
uint32_t local_apic_phys_addr = 0;
uint32_t io_apic_phys_addr = 0;

// FADT fields for shutdown
static uint32_t acpi_pm1a_cnt = 0;
static uint32_t acpi_pm1b_cnt = 0;
static uint32_t acpi_smi_cmd = 0;
static uint8_t acpi_enable_val = 0;
static int acpi_acpica_ready = 0;

static int checksum_valid(uint8_t *ptr, int len) {
  uint8_t sum = 0;
  for (int i = 0; i < len; i++) {
    sum += ptr[i];
  }
  return sum == 0;
}

static rsdp_descriptor_t *find_rsdp(void) {
  // Search EBDA
  uint16_t ebda_base_ptr = *(uint16_t *)0x40E;
  uint32_t ebda_start = ebda_base_ptr << 4;
  for (uint32_t addr = ebda_start; addr < ebda_start + 1024; addr += 16) {
    if (memcmp((void *)(uintptr_t)addr, "RSD PTR ", 8) == 0 &&
        checksum_valid((uint8_t *)(uintptr_t)addr, 20)) {
      return (rsdp_descriptor_t *)(uintptr_t)addr;
    }
  }

  // Search BIOS ROM from 0xE0000 to 0xFFFFF
  for (uint32_t addr = 0xE0000; addr < 0x100000; addr += 16) {
    if (memcmp((void *)(uintptr_t)addr, "RSD PTR ", 8) == 0 &&
        checksum_valid((uint8_t *)(uintptr_t)addr, 20)) {
      return (rsdp_descriptor_t *)(uintptr_t)addr;
    }
  }

  return 0;
}

static int parse_madt_internal(const madt_t *madt, int apply) {
  if (!madt || madt->header.length < sizeof(madt_t)) return -1;
  if (apply) {
    print_serial("ACPI: Parsing MADT...\n");
    local_apic_phys_addr = madt->local_apic_address;
  }

  const uint8_t *ptr = (const uint8_t *)madt + sizeof(madt_t);
  const uint8_t *end = (const uint8_t *)madt + madt->header.length;

  while (ptr + sizeof(madt_record_header_t) <= end) {
    const madt_record_header_t *record = (const madt_record_header_t *)ptr;
    if (record->length < sizeof(madt_record_header_t) ||
        ptr + record->length > end) {
      return -1;
    }

    if (apply) {
      if (record->type == 0 && record->length >= sizeof(madt_local_apic_t)) {
        // Processor Local APIC
        const madt_local_apic_t *lapic = (const madt_local_apic_t *)record;
        if (lapic->flags & 1) { // Processor is enabled
          if (num_cpus < MAX_CPUS) {
            cpus[num_cpus].apic_id = lapic->apic_id;
            cpus[num_cpus].is_bsp = (num_cpus == 0) ? 1 : 0;
            num_cpus++;
          }
        }
      } else if (record->type == 1 && record->length >= sizeof(madt_io_apic_t)) {
        // I/O APIC
        const madt_io_apic_t *ioapic = (const madt_io_apic_t *)record;
        io_apic_phys_addr = ioapic->io_apic_address;
      }
    }

    ptr += record->length;
  }

  if (apply) {
    bootlogf("ACPI: MADT parsed cpus=%u LAPIC=0x%x IOAPIC=0x%x", num_cpus,
             local_apic_phys_addr, io_apic_phys_addr);
  }
  return 0;
}

int acpi_validate_madt(const madt_t *madt) {
  return parse_madt_internal(madt, 0);
}

uint32_t acpi_get_pm1a_cnt(void) {
  return acpi_pm1a_cnt;
}

static void parse_madt(madt_t *madt) {
  (void)parse_madt_internal(madt, 1);
}

void acpi_init(void) {
  print_serial("ACPI: Initializing ACPICA...\n");
  num_cpus = 0;

  ACPI_STATUS status;

  status = AcpiInitializeSubsystem();
  if (ACPI_FAILURE(status)) {
    bootlogf("ACPI ERROR: AcpiInitializeSubsystem failed: %s (0x%x)",
             AcpiFormatException(status), status);
    return;
  }

  // Advertise modern Windows interfaces to firmware so DSDT unlocks I2C-HID
  // touchpads
  AcpiInstallInterface("Windows 2012");
  AcpiInstallInterface("Windows 2013");
  AcpiInstallInterface("Windows 2015");
  AcpiInstallInterface("Windows 2016");
  AcpiInstallInterface("Windows 2017");
  AcpiInstallInterface("Windows 2018");
  AcpiInstallInterface("Windows 2019");
  AcpiInstallInterface("Windows 2020");
  AcpiInstallInterface("Windows 2021");
  AcpiInstallInterface("Windows 2022");

  status = AcpiInitializeTables(NULL, 16, FALSE);
  if (ACPI_FAILURE(status)) {
    bootlogf("ACPI ERROR: AcpiInitializeTables failed: %s",
             AcpiFormatException(status));
    return;
  }

  status = AcpiLoadTables();
  if (ACPI_FAILURE(status)) {
    bootlogf("ACPI ERROR: AcpiLoadTables failed: %s",
             AcpiFormatException(status));
    return;
  }

  status = AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION);
  if (ACPI_FAILURE(status)) {
    bootlogf("ACPI ERROR: AcpiEnableSubsystem failed: %s",
             AcpiFormatException(status));
    return;
  }

  status = AcpiInitializeObjects(ACPI_FULL_INITIALIZATION);
  if (ACPI_FAILURE(status)) {
    bootlogf("ACPI ERROR: AcpiInitializeObjects failed: %s",
             AcpiFormatException(status));
    return;
  }

  acpi_acpica_ready = 1;
  print_serial("ACPI: ACPICA Subsystem initialized.\n");
  bootlog("ACPI: ACPICA Subsystem initialized successfully.");

  // Evaluate \_PIC(1) to select APIC/IOAPIC IRQ routing mode before AML device queries
  ACPI_OBJECT pic_arg;
  pic_arg.Type = ACPI_TYPE_INTEGER;
  pic_arg.Integer.Value = 1; // 1 = APIC
  ACPI_OBJECT_LIST pic_list = {1, &pic_arg};
  AcpiEvaluateObject(NULL, "\\_PIC", &pic_list, NULL);

  // Extract FADT power-management blocks for acpi_shutdown()
  ACPI_TABLE_HEADER *fadt_hdr = NULL;
  if (ACPI_SUCCESS(AcpiGetTable(ACPI_SIG_FADT, 1, &fadt_hdr)) && fadt_hdr &&
      fadt_hdr->Length >= sizeof(fadt_t)) {
    const fadt_t *fadt = (const fadt_t *)fadt_hdr;
    acpi_pm1a_cnt = fadt->pm1a_control_block;
    acpi_pm1b_cnt = fadt->pm1b_control_block;
    acpi_smi_cmd = fadt->smi_command_port;
    acpi_enable_val = fadt->acpi_enable;
    bootlogf("ACPI: FADT PM1a_CNT=0x%x PM1b_CNT=0x%x SMI_CMD=0x%x",
             acpi_pm1a_cnt, acpi_pm1b_cnt, acpi_smi_cmd);
  }

  // Parse MADT for CPUs and APIC
  ACPI_TABLE_HEADER *madt = NULL;
  status = AcpiGetTable(ACPI_SIG_MADT, 1, &madt);
  if (ACPI_SUCCESS(status) && madt) {
    parse_madt((madt_t *)madt);
  } else {
    bootlog("ACPI WARN: MADT not found");
  }

  print_serial("ACPI: Detected CPUs: ");
  char buf[16];
  k_itoa(num_cpus, buf);
  print_serial(buf);
  print_serial("\n");
}

static void shutdown_trace(const char *msg) {
  print_serial(msg);
  print_serial("\n");
  extern uint32_t *framebuffer;
  extern int screen_width;
  extern int screen_height;
  extern void vga_draw_rect(int x, int y, int w, int h, uint32_t color);
  extern void vga_draw_string_surface(int x, int y, const char *str,
                                      uint32_t color, uint32_t *buffer,
                                      int buf_w, int buf_h);
  vga_draw_rect(440, 415, 420, 24, 0xFF000000);
  if (framebuffer && screen_width > 0 && screen_height > 0) {
    vga_draw_string_surface(450, 420, msg, 0xFF94A3B8, framebuffer,
                            screen_width, screen_height);
  }
}

void acpi_shutdown(void) {
  static volatile int shutting_down = 0;
  if (__sync_lock_test_and_set(&shutting_down, 1)) {
    for (;;)
      __asm__ volatile("cli; hlt");
  }

  // Ensure kernel page tables are active using physical PML4 address (never virtual!)
  extern uint64_t kernel_pml4_phys;
  if (kernel_pml4_phys) {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    if (cr3 != kernel_pml4_phys) {
      __asm__ volatile("mov %0, %%cr3" : : "r"(kernel_pml4_phys) : "memory");
    }
  }

  shutdown_trace("ACPI: [1/5] Syncing storage...");

  // Phase 1: Sync filesystem caches and cleanly shut down storage controllers (IRQs enabled)
  page_cache_sync();
  nvme_shutdown();
  ahci_shutdown();

  shutdown_trace("ACPI: [2/5] Stopping DMA...");

  // Phase 2: Quiesce active DMA devices (HDA audio & xHCI USB)
  hda_shutdown();
  rust_xhci_shutdown();

  shutdown_trace("ACPI: [3/5] Preparing S5 (_PTS)...");

  // Phase 3: Prepare ACPI S5 via ACPICA (must run with IRQs enabled for AML _PTS/_S5)
  ACPI_STATUS prep_status = AE_ERROR;
  if (acpi_acpica_ready) {
    prep_status = AcpiEnterSleepStatePrep(ACPI_STATE_S5);
    if (ACPI_SUCCESS(prep_status)) {
      print_serial("ACPI: AcpiEnterSleepStatePrep(S5) succeeded\n");
    } else {
      print_serial("ACPI: AcpiEnterSleepStatePrep(S5) failed, will use fallback\n");
    }
    AcpiDisableAllGpes();
  }

  shutdown_trace("ACPI: [4/5] Halting AP CPUs...");

  // Phase 4: Stop AP cores and mask IOAPIC -> LAPIC -> PIC (matches Linux native_machine_shutdown)
  smp_halt_other_cpus();
  apic_mask_all();
  __asm__ volatile("cli");

  shutdown_trace("ACPI: [5/5] Entering S5 power-off...");

  // Phase 5a: Primary S5 entry via ACPICA (handles Legacy PM1a/PM1b + Hardware-Reduced SleepControl)
  if (acpi_acpica_ready && ACPI_SUCCESS(prep_status)) {
    print_serial("ACPI: Entering S5 via AcpiEnterSleepState...\n");
    ACPI_STATUS sleep_status = AcpiEnterSleepState(ACPI_STATE_S5);
    if (ACPI_FAILURE(sleep_status)) {
      print_serial("ACPI: AcpiEnterSleepState(S5) failed, falling back\n");
    }
  }

  // Phase 5b: Raw FADT PM1a/PM1b fallback (if ACPICA was unavailable or failed)
  if (acpi_pm1a_cnt) {
    if (acpi_smi_cmd && acpi_enable_val) {
      outb(acpi_smi_cmd, acpi_enable_val);
      for (volatile int i = 0; i < 1000000; i++)
        __asm__ volatile("pause");
    }
    uint8_t slp_a_u8 = 5, slp_b_u8 = 5;
    if (acpi_acpica_ready) {
      UINT8 ta = 5, tb = 5;
      if (ACPI_SUCCESS(AcpiGetSleepTypeData(ACPI_STATE_S5, &ta, &tb))) {
        slp_a_u8 = (ta <= 7) ? ta : 5;
        slp_b_u8 = (tb <= 7) ? tb : slp_a_u8;
      }
    }
    uint16_t slp_a = slp_a_u8;
    uint16_t slp_b = slp_b_u8;
    outw(acpi_pm1a_cnt, (uint16_t)(slp_a << 10));
    if (acpi_pm1b_cnt) outw(acpi_pm1b_cnt, (uint16_t)(slp_b << 10));
    outw(acpi_pm1a_cnt, (uint16_t)((slp_a << 10) | ACPI_SLP_EN));
    if (acpi_pm1b_cnt) outw(acpi_pm1b_cnt, (uint16_t)((slp_b << 10) | ACPI_SLP_EN));
  }

  // Phase 5c: Emulator shutdown ports (Bochs / QEMU / VirtualBox)
  outw(0xB004, 0x2000);
  outw(0x604, 0x2000);
  outw(0x4004, 0x3400);

  // Never triple-fault on shutdown (that would reboot instead of powering off)
  print_serial("ACPI: Shutdown halted safely.\n");
  for (;;)
    __asm__ volatile("cli; hlt");
}

void acpi_reboot(void) {
  print_serial("ACPI: Initiating reboot...\n");

  // Method 1: Keyboard controller reset (8042)
  uint8_t good = 0x02;
  while (good & 0x02)
    good = inb(0x64);
  outb(0x64, 0xFE); // Pulse reset line

  // Method 2: Triple fault
  __asm__ volatile("cli");
  // Load a null IDT and trigger an interrupt
  struct {
    uint16_t limit;
    uint64_t base;
  } __attribute__((packed)) null_idt = {0, 0};
  __asm__ volatile("lidt %0" : : "m"(null_idt));
  __asm__ volatile("int $3");

  // Should never reach here
  while (1)
    __asm__ volatile("hlt");
}

#define MAX_ACPI_I2C_CTRLS 8

typedef struct {
  ACPI_HANDLE handle;
  uint64_t mmio_phys;
  char name[8];
  char hid[16];
} acpi_i2c_ctrl_t;

static acpi_i2c_ctrl_t s_acpi_i2c_ctrls[MAX_ACPI_I2C_CTRLS];
static int s_acpi_i2c_ctrl_count = 0;

static acpi_i2c_tpad_t s_acpi_i2c_tpads[MAX_ACPI_I2C_TPADS];
static int s_acpi_i2c_tpad_count = 0;

volatile int g_acpi_ctrl_count = 0;
volatile int g_acpi_tpad_count = 0;
volatile uint8_t g_acpi_tpad_addr = 0;
char g_acpi_tpad_name[8] = {0};
char g_acpi_tpad_hid[16] = {0};
acpi_i2c_tpad_t g_acpi_tpads_all[MAX_ACPI_I2C_TPADS];

static ACPI_STATUS crs_i2c_ctrl_callback(ACPI_RESOURCE *res, void *context) {
  uint64_t *mmio = (uint64_t *)context;
  if (!res || !mmio)
    return AE_OK;

  if (res->Type == ACPI_RESOURCE_TYPE_FIXED_MEMORY32) {
    if (*mmio == 0 && res->Data.FixedMemory32.Address != 0) {
      *mmio = (uint64_t)res->Data.FixedMemory32.Address;
    }
  } else if (res->Type == ACPI_RESOURCE_TYPE_MEMORY32) {
    if (*mmio == 0 && res->Data.Memory32.Minimum != 0) {
      *mmio = (uint64_t)res->Data.Memory32.Minimum;
    }
  } else if (res->Type == ACPI_RESOURCE_TYPE_MEMORY24) {
    if (*mmio == 0 && res->Data.Memory24.Minimum != 0) {
      *mmio = (uint64_t)res->Data.Memory24.Minimum;
    }
  } else if (res->Type == ACPI_RESOURCE_TYPE_ADDRESS16) {
    if (*mmio == 0 && res->Data.Address16.Address.Minimum != 0) {
      *mmio = (uint64_t)res->Data.Address16.Address.Minimum;
    }
  } else if (res->Type == ACPI_RESOURCE_TYPE_ADDRESS32) {
    if (*mmio == 0 && res->Data.Address32.Address.Minimum != 0) {
      *mmio = (uint64_t)res->Data.Address32.Address.Minimum;
    }
  } else if (res->Type == ACPI_RESOURCE_TYPE_ADDRESS64) {
    if (*mmio == 0 && res->Data.Address64.Address.Minimum != 0) {
      *mmio = (uint64_t)res->Data.Address64.Address.Minimum;
    }
  } else if (res->Type == ACPI_RESOURCE_TYPE_EXTENDED_ADDRESS64) {
    if (*mmio == 0 && res->Data.ExtAddress64.Address.Minimum != 0) {
      *mmio = (uint64_t)res->Data.ExtAddress64.Address.Minimum;
    }
  }
  return AE_OK;
}

static ACPI_STATUS crs_i2c_tpad_callback(ACPI_RESOURCE *res, void *context) {
  uint8_t *slave_addr = (uint8_t *)context;
  if (!res || !slave_addr)
    return AE_OK;

  if (res->Type == ACPI_RESOURCE_TYPE_SERIAL_BUS) {
    if (res->Data.CommonSerialBus.Type == ACPI_RESOURCE_SERIAL_TYPE_I2C) {
      uint16_t addr = res->Data.I2cSerialBus.SlaveAddress;
      if (addr > 0x7F)
        addr >>= 1; // Shift 8-bit to 7-bit if needed
      if (addr >= 0x08 && addr <= 0x77 && *slave_addr == 0) {
        *slave_addr = (uint8_t)addr;
      }
    }
  }
  return AE_OK;
}

static uint16_t acpi_eval_i2c_hid_dsm(ACPI_HANDLE handle) {
  // Microsoft I2C-HID DSM GUID: 3CDFF6F7-4267-4555-AD05-B30A3D8938DE
  static const uint8_t s_hid_dsm_guid[16] = {0xF7, 0xF6, 0xDF, 0x3C, 0x67, 0x42,
                                             0x55, 0x45, 0xAD, 0x05, 0xB3, 0x0A,
                                             0x3D, 0x89, 0x38, 0xDE};
  ACPI_OBJECT args[4];
  args[0].Type = ACPI_TYPE_BUFFER;
  args[0].Buffer.Length = 16;
  args[0].Buffer.Pointer = (UINT8 *)s_hid_dsm_guid;
  args[1].Type = ACPI_TYPE_INTEGER;
  args[1].Integer.Value = 1; // Revision 1
  args[2].Type = ACPI_TYPE_INTEGER;
  args[2].Integer.Value = 1; // Function 1: HID Descriptor Address
  args[3].Type = ACPI_TYPE_PACKAGE;
  args[3].Package.Count = 0;
  args[3].Package.Elements = NULL;
  ACPI_OBJECT_LIST arg_list = {4, args};

  ACPI_BUFFER ret_buf = {ACPI_ALLOCATE_BUFFER, NULL};
  uint16_t reg_val = 0x0020; // Default fallback to Lenovo standard
  if (ACPI_SUCCESS(AcpiEvaluateObject(handle, "_DSM", &arg_list, &ret_buf)) &&
      ret_buf.Pointer) {
    ACPI_OBJECT *ret_obj = (ACPI_OBJECT *)ret_buf.Pointer;
    if (ret_obj->Type == ACPI_TYPE_INTEGER) {
      reg_val = (uint16_t)(ret_obj->Integer.Value & 0xFFFF);
    }
    AcpiOsFree(ret_buf.Pointer);
  }
  return reg_val;
}

static ACPI_STATUS acpi_i2c_walk_callback(ACPI_HANDLE object,
                                          UINT32 nesting_level, void *context,
                                          void **return_value) {
  (void)nesting_level;
  (void)context;
  (void)return_value;

  ACPI_DEVICE_INFO *info = NULL;
  ACPI_STATUS status = AcpiGetObjectInfo(object, &info);
  if (ACPI_FAILURE(status) || !info) {
    return AE_OK;
  }

  char name[5];
  memcpy(name, &info->Name, 4);
  name[4] = '\0';

  const char *hid_str =
      (info->Valid & ACPI_VALID_HID) ? info->HardwareId.String : "";

  // Check if I2C Host Controller
  int is_i2c_ctrl = 0;
  if (hid_str && hid_str[0]) {
    if (strncmp(hid_str, "INTC10", 6) == 0 ||
        strncmp(hid_str, "INT344", 6) == 0 ||
        strncmp(hid_str, "INT343", 6) == 0 ||
        strncmp(hid_str, "INT33C", 6) == 0 ||
        strncmp(hid_str, "80860A", 6) == 0 ||
        strncmp(hid_str, "80865A", 6) == 0 ||
        strncmp(hid_str, "80860F", 6) == 0 ||
        strncmp(hid_str, "808662", 6) == 0 ||
        strncmp(hid_str, "AMDI00", 6) == 0 ||
        strncmp(hid_str, "AMDI05", 6) == 0 ||
        strncmp(hid_str, "AMD001", 6) == 0) {
      is_i2c_ctrl = 1;
    }
  }
  if (!is_i2c_ctrl) {
    if (name[0] == 'I' && name[1] == '2' && name[2] == 'C' && name[3] >= '0' &&
        name[3] <= '9') {
      is_i2c_ctrl = 1;
    }
  }

  // Check if Touchpad device
  int is_tpad = 0;
  if (hid_str && hid_str[0]) {
    if (strncmp(hid_str, "PNP0C50", 7) == 0 ||
        strncmp(hid_str, "MSFT0001", 8) == 0 ||
        strncmp(hid_str, "MSFT0004", 8) == 0 ||
        strncmp(hid_str, "MSFT", 4) == 0 || strncmp(hid_str, "ELAN", 4) == 0 ||
        strncmp(hid_str, "SYNA", 4) == 0 || strncmp(hid_str, "ALPS", 4) == 0 ||
        strncmp(hid_str, "FTE", 3) == 0 || strncmp(hid_str, "GXTP", 4) == 0 ||
        strncmp(hid_str, "GDX", 3) == 0 || strncmp(hid_str, "GDIX", 4) == 0 ||
        strncmp(hid_str, "CYPR", 4) == 0 || strncmp(hid_str, "DELL0", 5) == 0 ||
        strncmp(hid_str, "HNT", 3) == 0 || strncmp(hid_str, "PIX", 3) == 0) {
      is_tpad = 1;
    }
  }
  if (!is_tpad && (info->Valid & ACPI_VALID_CID) &&
      info->CompatibleIdList.Count > 0) {
    for (UINT32 c = 0; c < info->CompatibleIdList.Count; c++) {
      const char *cid = info->CompatibleIdList.Ids[c].String;
      if (cid &&
          (strncmp(cid, "PNP0C50", 7) == 0 ||
           strncmp(cid, "MSFT0001", 8) == 0 ||
           strncmp(cid, "MSFT0004", 8) == 0 || strncmp(cid, "ELAN", 4) == 0 ||
           strncmp(cid, "SYNA", 4) == 0)) {
        is_tpad = 1;
        break;
      }
    }
  }
  if (!is_tpad) {
    // Only match known trackpad device prefixes (never MOU / TPM / MSF)
    if (strncmp(name, "TPD", 3) == 0 || strncmp(name, "TPL", 3) == 0 ||
        strncmp(name, "ETP", 3) == 0 || strncmp(name, "SYN", 3) == 0 ||
        strncmp(name, "ELA", 3) == 0) {
      is_tpad = 1;
    }
  }

  // Explicitly ignore TPM (Trusted Platform Module)
  if (strncmp(name, "TPM", 3) == 0) {
    is_tpad = 0;
  }

  if (is_i2c_ctrl && s_acpi_i2c_ctrl_count < MAX_ACPI_I2C_CTRLS) {
    uint64_t mmio = 0;
    AcpiWalkResources(object, "_CRS", crs_i2c_ctrl_callback, &mmio);
    acpi_i2c_ctrl_t *ctrl = &s_acpi_i2c_ctrls[s_acpi_i2c_ctrl_count++];
    ctrl->handle = object;
    ctrl->mmio_phys = mmio;
    strncpy(ctrl->name, name, sizeof(ctrl->name) - 1);
    strncpy(ctrl->hid, hid_str ? hid_str : "", sizeof(ctrl->hid) - 1);
    bootlogf("ACPI: Found I2C Ctrl %s (HID: %s) MMIO: 0x%x", name,
             hid_str ? hid_str : "none", (uint32_t)mmio);
  }

  if (is_tpad && s_acpi_i2c_tpad_count < MAX_ACPI_I2C_TPADS) {
    uint8_t slave_addr = 0;
    AcpiWalkResources(object, "_CRS", crs_i2c_tpad_callback, &slave_addr);

    acpi_i2c_tpad_t *tpad = &s_acpi_i2c_tpads[s_acpi_i2c_tpad_count++];
    tpad->handle = object;
    tpad->slave_addr = slave_addr;
    tpad->sta = 0x0F;
    tpad->desc_reg = 0x0020;
    strncpy(tpad->name, name, sizeof(tpad->name) - 1);
    strncpy(tpad->hid, hid_str ? hid_str : "", sizeof(tpad->hid) - 1);
    tpad->parent_name[0] = '\0';
    tpad->parent_adr = 0;

    // Evaluate _STA (Status)
    ACPI_OBJECT sta_obj;
    ACPI_BUFFER sta_buf = {sizeof(sta_obj), &sta_obj};
    if (ACPI_SUCCESS(AcpiEvaluateObject(object, "_STA", NULL, &sta_buf)) &&
        sta_obj.Type == ACPI_TYPE_INTEGER) {
      tpad->sta = (uint8_t)(sta_obj.Integer.Value & 0xFF);
    }

    // Evaluate Microsoft I2C-HID _DSM for Descriptor Register
    tpad->desc_reg = acpi_eval_i2c_hid_dsm(object);

    ACPI_HANDLE parent = NULL;
    if (ACPI_SUCCESS(AcpiGetParent(object, &parent)) && parent) {
      ACPI_BUFFER name_buf = {sizeof(tpad->parent_name), tpad->parent_name};
      AcpiGetName(parent, ACPI_SINGLE_NAME, &name_buf);

      ACPI_OBJECT adr_obj;
      ACPI_BUFFER adr_buf = {sizeof(adr_obj), &adr_obj};
      if (ACPI_SUCCESS(AcpiEvaluateObject(parent, "_ADR", NULL, &adr_buf)) &&
          adr_obj.Type == ACPI_TYPE_INTEGER) {
        tpad->parent_adr = adr_obj.Integer.Value;
      }

      // Transition parent controller to D0 Full Power
      AcpiEvaluateObject(parent, "_PS0", NULL, NULL);
    }

    // Transition physical touchpad chip to D0 (de-assert GPIO reset & enable
    // power rail)
    AcpiEvaluateObject(object, "_PS0", NULL, NULL);

    bootlogf("ACPI: Found Touchpad %s (HID: %s, Parent: %s ADR: 0x%x STA: 0x%x "
             "Reg: 0x%x) I2C Addr: 0x%x",
             name, hid_str ? hid_str : "none",
             tpad->parent_name[0] ? tpad->parent_name : "none",
             (uint32_t)tpad->parent_adr, (unsigned)tpad->sta,
             (unsigned)tpad->desc_reg, (unsigned)slave_addr);
  }

  ACPI_FREE(info);
  return AE_OK;
}

static void acpi_try_register_pci_i2c(uint8_t bus, uint8_t dev, uint8_t fn) {
  uint16_t ven = pci_config_read_word(bus, dev, fn, 0);
  uint16_t dev_id = pci_config_read_word(bus, dev, fn, 2);
  uint16_t classCode = pci_config_read_word(bus, dev, fn, 0x0A);
  uint32_t bar0 = pci_config_read_dword(bus, dev, fn, 0x10);

  if (bus == 0 && dev == 21 && fn == 0) {
    g_d21_vid = ven;
    g_d21_did = dev_id;
    g_d21_cls = classCode;
    g_d21_bar = bar0;
  }

  if (ven != 0x8086 && ven != 0x1022)
    return;

  // Exclude known non-I2C (like SPI Flash 0x7A24)
  if (ven == 0x8086 && dev_id == 0x7A24)
    return;

  // On Bus 0, Device 21 is exclusively the Intel Serial IO I2C controller
  // Accept classCode 0x1180 (Signal Processing - Other) and 0x0C80 (Serial Bus - Other)
  int is_valid = 0;
  if (bus == 0 && (dev == 21 || dev == 25)) {
    if (classCode == 0x0C80 || classCode == 0x1180 || classCode == 0x0000)
      is_valid = 1;
  } else if (classCode == 0x0C80) {
    is_valid = 1;
  }
  if (!is_valid)
    return;

  // Wake controller to D0 Full Power and enable Memory Space (bit 1) + Bus Master (bit 2)
  i2c_pci_wake_to_d0(bus, dev, fn);

  bar0 = pci_config_read_dword(bus, dev, fn, 0x10);
  uint32_t bar1 = pci_config_read_dword(bus, dev, fn, 0x14);

  // If BAR0 is unassigned (base address bits 31:4 are 0), assign standard MMIO aperture!
  uint64_t mmio = (uint64_t)(bar0 & 0xFFFFFFF0UL);
  if ((bar0 & 0x06) == 0x04)
    mmio |= ((uint64_t)bar1 << 32);

  if (mmio == 0 && (bar0 & 0x01) == 0) {
    uint32_t assigned = 0;
    // Check if ACPI _CRS found an address for this controller
    for (int c = 0; c < s_acpi_i2c_ctrl_count; c++) {
      if (s_acpi_i2c_ctrls[c].mmio_phys != 0) {
        if (s_acpi_i2c_ctrls[c].name[0] == 'I' && s_acpi_i2c_ctrls[c].name[1] == '2' &&
            s_acpi_i2c_ctrls[c].name[2] == 'C' && (s_acpi_i2c_ctrls[c].name[3] - '0') == fn) {
          assigned = (uint32_t)s_acpi_i2c_ctrls[c].mmio_phys;
          break;
        }
      }
    }
    if (assigned == 0) {
      if (dev == 21) {
        assigned = 0xFE020000UL + ((uint32_t)fn * 0x2000UL);
      } else if (dev == 25) {
        assigned = 0xFE028000UL + ((uint32_t)fn * 0x2000UL);
      } else {
        assigned = 0xFE020000UL;
      }
    }

    // Program BAR0: keep the BAR flag bits (e.g. 0x04 for 64-bit mem)
    pci_config_write_dword(bus, dev, fn, 0x10, assigned | (bar0 & 0x0FUL));
    pci_config_write_dword(bus, dev, fn, 0x14, 0); // Upper 32-bit = 0
    uint16_t cmd = pci_config_read_word(bus, dev, fn, 0x04);
    cmd |= 0x06; // Memory Space (bit 1) + Bus Master (bit 2)
    pci_config_write_word(bus, dev, fn, 0x04, cmd);

    bar0 = pci_config_read_dword(bus, dev, fn, 0x10);
    bar1 = pci_config_read_dword(bus, dev, fn, 0x14);
    if (bus == 0 && dev == 21 && fn == 0) {
      g_d21_bar = bar0;
    }

    if ((bar0 & 0xFFFFFFF0UL) != 0) {
      mmio = (uint64_t)(bar0 & 0xFFFFFFF0UL);
      if ((bar0 & 0x06) == 0x04)
        mmio |= ((uint64_t)bar1 << 32);
    } else {
      // Even if PCI BAR readback is 0, on Intel PCH the hardware decodes the fixed aperture
      mmio = (uint64_t)assigned;
    }
  }

  if (mmio != 0) {
    // Check if this host is already registered
    for (int h = 0; h < g_pci_i2c_host_count; h++) {
      if (g_pci_i2c_hosts[h].bus == bus && g_pci_i2c_hosts[h].device == dev &&
          g_pci_i2c_hosts[h].function == fn) {
        if (g_pci_i2c_hosts[h].mmio_phys == 0) {
          g_pci_i2c_hosts[h].mmio_phys = mmio;
          if (h == 0) g_i2c_h0_bar = (uint32_t)mmio;
          if (h == 1) g_i2c_h1_bar = (uint32_t)mmio;
        }
        return;
      }
    }

    if (g_pci_i2c_host_count < MAX_I2C_HOSTS) {
      int idx = g_pci_i2c_host_count++;
      g_pci_i2c_hosts[idx].bus = bus;
      g_pci_i2c_hosts[idx].device = dev;
      g_pci_i2c_hosts[idx].function = fn;
      g_pci_i2c_hosts[idx].mmio_phys = mmio;
      g_pci_i2c_hosts[idx].pci_id = ((uint32_t)ven << 16) | dev_id;
      if (idx == 0)
        g_i2c_h0_bar = (uint32_t)mmio;
      if (idx == 1)
        g_i2c_h1_bar = (uint32_t)mmio;
      bootlogf("ACPI: Registered PCI I2C Host #%d B%u D%u F%u MMIO: 0x%x Ven: "
               "0x%x Dev: 0x%x",
               idx, bus, dev, fn, (uint32_t)mmio, ven, dev_id);
    }
  }
}

void acpi_discover_i2c_devices(void) {
  print_serial(
      "ACPI: Walking namespace for Serial IO I2C and Touchpad devices...\n");
  bootlog("ACPI: Scanning namespace for I2C and Touchpads...");

  s_acpi_i2c_ctrl_count = 0;
  s_acpi_i2c_tpad_count = 0;

  AcpiWalkNamespace(ACPI_TYPE_DEVICE, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX,
                    acpi_i2c_walk_callback, NULL, NULL, NULL);

  g_acpi_ctrl_count = s_acpi_i2c_ctrl_count;
  g_acpi_tpad_count = s_acpi_i2c_tpad_count;
  memcpy((void *)g_acpi_tpads_all, s_acpi_i2c_tpads, sizeof(s_acpi_i2c_tpads));

  // Allow 20ms settling time for touchpads to complete power-on reset after
  // _PS0
  for (volatile int d = 0; d < 20000; d++) {
    inb(0x80);
  }

  // Resolve parent controller directly from ACPI touchpad parent_adr
  for (int t = 0; t < s_acpi_i2c_tpad_count; t++) {
    uint64_t adr = s_acpi_i2c_tpads[t].parent_adr;
    if (adr != 0) {
      uint8_t dev = (uint8_t)((adr >> 16) & 0x1F);
      uint8_t fn = (uint8_t)(adr & 0x07);
      acpi_try_register_pci_i2c(0, dev, fn);
    }
  }

  // Also sweep standard Intel Serial IO slots on Bus 0 (Device 21 fn 0..3, Device 25 fn 0..1)
  for (uint8_t fn = 0; fn < 4; fn++) {
    acpi_try_register_pci_i2c(0, 21, fn); // Intel I2C0-3
  }
  for (uint8_t fn = 0; fn < 2; fn++) {
    acpi_try_register_pci_i2c(0, 25, fn); // Intel I2C4-5
  }

  uint8_t preferred_slave = 0;
  for (int t = 0; t < s_acpi_i2c_tpad_count; t++) {
    if (s_acpi_i2c_tpads[t].slave_addr != 0 &&
        (s_acpi_i2c_tpads[t].sta & 0x01)) {
      preferred_slave = s_acpi_i2c_tpads[t].slave_addr;
      g_acpi_tpad_addr = preferred_slave;
      strncpy(g_acpi_tpad_name, s_acpi_i2c_tpads[t].name,
              sizeof(g_acpi_tpad_name) - 1);
      strncpy(g_acpi_tpad_hid, s_acpi_i2c_tpads[t].hid,
              sizeof(g_acpi_tpad_hid) - 1);
      break;
    }
  }
  if (preferred_slave == 0) {
    for (int t = 0; t < s_acpi_i2c_tpad_count; t++) {
      if (s_acpi_i2c_tpads[t].slave_addr != 0) {
        preferred_slave = s_acpi_i2c_tpads[t].slave_addr;
        g_acpi_tpad_addr = preferred_slave;
        strncpy(g_acpi_tpad_name, s_acpi_i2c_tpads[t].name,
                sizeof(g_acpi_tpad_name) - 1);
        strncpy(g_acpi_tpad_hid, s_acpi_i2c_tpads[t].hid,
                sizeof(g_acpi_tpad_hid) - 1);
        break;
      }
    }
  }

  print_serial("ACPI: I2C scan complete. Controllers found: ");
  char num[16];
  k_itoa(s_acpi_i2c_ctrl_count, num);
  print_serial(num);
  print_serial(", Touchpads found: ");
  k_itoa(s_acpi_i2c_tpad_count, num);
  print_serial(num);
  print_serial("\n");

  // Phase 1: If any ACPI touchpad identified a specific parent host controller,
  // probe that matched host FIRST!
  if (!g_i2c_touchpad_active && g_pci_i2c_host_count > 0) {
    for (int t = 0; t < s_acpi_i2c_tpad_count; t++) {
      if (g_i2c_touchpad_active)
        break;
      if (s_acpi_i2c_tpads[t].sta == 0x00)
        continue; // Skip disabled dummy devices

      uint64_t target_adr = s_acpi_i2c_tpads[t].parent_adr;
      const char *pname = s_acpi_i2c_tpads[t].parent_name;
      uint8_t slave = s_acpi_i2c_tpads[t].slave_addr;
      uint16_t reg = s_acpi_i2c_tpads[t].desc_reg;
      if (reg == 0)
        reg = 0x0001;

      for (int h = 0; h < g_pci_i2c_host_count; h++) {
        if (g_i2c_touchpad_active)
          break;
        uint32_t host_pci_adr = ((uint32_t)g_pci_i2c_hosts[h].device << 16) |
                                g_pci_i2c_hosts[h].function;
        int is_match = 0;
        if (target_adr != 0 && host_pci_adr == (uint32_t)target_adr) {
          is_match = 1;
        } else if (pname[0] == 'I' && pname[1] == '2' && pname[2] == 'C') {
          int idx = pname[3] - '0';
          if (idx == h ||
              (idx >= 0 && idx == (int)g_pci_i2c_hosts[h].function)) {
            is_match = 1;
          }
        }

        if (is_match) {
          bootlogf(
              "ACPI: MATCHED TPad %s to Host #%d (0x%x) ADR: 0x%x Reg: 0x%x",
              s_acpi_i2c_tpads[t].name, h,
              (uint32_t)g_pci_i2c_hosts[h].mmio_phys, host_pci_adr, reg);
          if (slave != 0) {
            i2c_hid_probe_host(&g_pci_i2c_hosts[h], slave, reg);
            if (!g_i2c_touchpad_active && reg != 0x0020)
              i2c_hid_probe_host(&g_pci_i2c_hosts[h], slave, 0x0020);
            if (!g_i2c_touchpad_active && reg != 0x0001)
              i2c_hid_probe_host(&g_pci_i2c_hosts[h], slave, 0x0001);
            if (!g_i2c_touchpad_active)
              i2c_hid_probe_host(&g_pci_i2c_hosts[h], 0x38, reg);
            if (!g_i2c_touchpad_active && reg != 0x0020)
              i2c_hid_probe_host(&g_pci_i2c_hosts[h], 0x38, 0x0020);
          } else {
            // If TPad had no explicit address (like TPD0), probe 0x38 first,
            // then standard 0x15, 0x2C, 0x20
            i2c_hid_probe_host(&g_pci_i2c_hosts[h], 0x38, reg);
            if (!g_i2c_touchpad_active)
              i2c_hid_probe_host(&g_pci_i2c_hosts[h], 0x15, reg);
            if (!g_i2c_touchpad_active)
              i2c_hid_probe_host(&g_pci_i2c_hosts[h], 0x2C, reg);
            if (!g_i2c_touchpad_active)
              i2c_hid_probe_host(&g_pci_i2c_hosts[h], 0x20, reg);
          }
        }
      }
    }
  }

  // Phase 2: Probe controllers discovered via ACPI namespace
  for (int i = 0; i < s_acpi_i2c_ctrl_count; i++) {
    if (g_i2c_touchpad_active)
      break;
    for (int t = 0; t < s_acpi_i2c_tpad_count; t++) {
      if (g_i2c_touchpad_active)
        break;
      if (s_acpi_i2c_tpads[t].sta == 0x00)
        continue;
      if (s_acpi_i2c_tpads[t].slave_addr != 0) {
        bootlogf("ACPI: Probing Ctrl %s with TPad %s (0x%02x)...",
                 s_acpi_i2c_ctrls[i].name, s_acpi_i2c_tpads[t].name,
                 (unsigned)s_acpi_i2c_tpads[t].slave_addr);
        uint16_t reg = s_acpi_i2c_tpads[t].desc_reg
                           ? s_acpi_i2c_tpads[t].desc_reg
                           : 0x0001;
        i2c_hid_acpi_init(s_acpi_i2c_ctrls[i].mmio_phys,
                          s_acpi_i2c_tpads[t].slave_addr, reg);
        if (!g_i2c_touchpad_active && reg != 0x0020) {
          i2c_hid_acpi_init(s_acpi_i2c_ctrls[i].mmio_phys,
                            s_acpi_i2c_tpads[t].slave_addr, 0x0020);
        }
        if (!g_i2c_touchpad_active && reg != 0x0001) {
          i2c_hid_acpi_init(s_acpi_i2c_ctrls[i].mmio_phys,
                            s_acpi_i2c_tpads[t].slave_addr, 0x0001);
        }
      }
    }
  }

  // Phase 3: Probe ALL controllers discovered during PCI scan with touchpad
  // slave addresses
  if (!g_i2c_touchpad_active && g_pci_i2c_host_count > 0) {
    for (int h = 0; h < g_pci_i2c_host_count; h++) {
      if (g_i2c_touchpad_active)
        break;
      if (g_pci_i2c_hosts[h].mmio_phys == 0)
        continue;

      for (int t = 0; t < s_acpi_i2c_tpad_count; t++) {
        if (g_i2c_touchpad_active)
          break;
        if (s_acpi_i2c_tpads[t].sta == 0x00)
          continue;
        if (s_acpi_i2c_tpads[t].slave_addr != 0) {
          uint16_t reg = s_acpi_i2c_tpads[t].desc_reg
                             ? s_acpi_i2c_tpads[t].desc_reg
                             : 0x0001;
          bootlogf("ACPI: Probing Host #%d (0x%x) with TPad %s (0x%02x)...", h,
                   (uint32_t)g_pci_i2c_hosts[h].mmio_phys,
                   s_acpi_i2c_tpads[t].name,
                   (unsigned)s_acpi_i2c_tpads[t].slave_addr);
          i2c_hid_probe_host(&g_pci_i2c_hosts[h],
                             s_acpi_i2c_tpads[t].slave_addr, reg);
          if (!g_i2c_touchpad_active && reg != 0x0020) {
            i2c_hid_probe_host(&g_pci_i2c_hosts[h],
                               s_acpi_i2c_tpads[t].slave_addr, 0x0020);
          }
          if (!g_i2c_touchpad_active && reg != 0x0001) {
            i2c_hid_probe_host(&g_pci_i2c_hosts[h],
                               s_acpi_i2c_tpads[t].slave_addr, 0x0001);
          }
        }
      }
      if (!g_i2c_touchpad_active) {
        // Also probe standard Lenovo Elan/Focaltech 0x36, 0x38, 0x15, 0x2C
        i2c_hid_probe_host(&g_pci_i2c_hosts[h], 0x36, 0x0001);
        if (!g_i2c_touchpad_active)
          i2c_hid_probe_host(&g_pci_i2c_hosts[h], 0x36, 0x0020);
        if (!g_i2c_touchpad_active)
          i2c_hid_probe_host(&g_pci_i2c_hosts[h], 0x38, 0x0001);
        if (!g_i2c_touchpad_active)
          i2c_hid_probe_host(&g_pci_i2c_hosts[h], 0x38, 0x0020);
        if (!g_i2c_touchpad_active)
          i2c_hid_probe_host(&g_pci_i2c_hosts[h], 0x15, 0x0020);
        if (!g_i2c_touchpad_active)
          i2c_hid_probe_host(&g_pci_i2c_hosts[h], 0x2C, 0x0020);
      }
    }
  }
}
