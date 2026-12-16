#include "../acpica_clean/source/include/acpi.h"
#include "../mm/heap.h"
#include "../sched/task.h"
#include "../../drivers/bus/ports.h"
#include "../../drivers/bus/pci.h"
#include "../../drivers/bus/timer.h"
#include "../string.h"
#include "../diag/debug.h"
#include "../sched/spinlock.h"
#include "../../boot/boot_info.h"

extern uint64_t get_timer_ms_hires(void);

// Globals
static uint64_t acpi_root_pointer = 0;

ACPI_STATUS AcpiOsInitialize(void) {
    print_serial("[ACPI] AcpiOsInitialize called!\n");
    return AE_OK;
}
ACPI_STATUS AcpiOsTerminate(void) { return AE_OK; }

ACPI_PHYSICAL_ADDRESS AcpiOsGetRootPointer(void) {
    if (acpi_root_pointer) return acpi_root_pointer;

    boot_info_t *info = get_boot_info();
    if (info && info->magic == BOOT_INFO_MAGIC && info->rsdp_addr != 0) {
        acpi_root_pointer = (ACPI_PHYSICAL_ADDRESS)info->rsdp_addr;
        return acpi_root_pointer;
    }

    // BIOS memory search for "RSD PTR " (0xE0000 - 0x100000)
    for (uintptr_t addr = 0xE0000; addr < 0x100000; addr += 16) {
        if (memcmp((const void *)addr, "RSD PTR ", 8) == 0) {
            const uint8_t *b = (const uint8_t *)addr;
            uint8_t sum = 0;
            for (int i = 0; i < 20; i++) sum += b[i];
            if (sum == 0) {
                acpi_root_pointer = (ACPI_PHYSICAL_ADDRESS)addr;
                print_serial("[ACPI] Found RSDP in BIOS memory: 0x");
                char hx[16];
                k_itoa_hex((uint32_t)addr, hx);
                print_serial(hx);
                print_serial("\n");
                return acpi_root_pointer;
            }
        }
    }

    return 0;
}

void AcpiOsSetRootPointer(ACPI_PHYSICAL_ADDRESS ptr) {
    acpi_root_pointer = ptr;
}

ACPI_STATUS AcpiOsPredefinedOverride(const ACPI_PREDEFINED_NAMES *InitVal, ACPI_STRING *NewVal) {
    *NewVal = NULL;
    return AE_OK;
}

ACPI_STATUS AcpiOsTableOverride(ACPI_TABLE_HEADER *ExistingTable, ACPI_TABLE_HEADER **NewTable) {
    *NewTable = NULL;
    return AE_OK;
}

ACPI_STATUS AcpiOsPhysicalTableOverride(ACPI_TABLE_HEADER *ExistingTable, ACPI_PHYSICAL_ADDRESS *NewAddress, UINT32 *NewTableLength) {
    *NewAddress = 0;
    return AE_OK;
}

// Memory Management
void *AcpiOsAllocate(ACPI_SIZE Size) {
    void *ptr = kmalloc(Size);
    if (!ptr) {
        // We use print_serial to see it in the log
        char buf[64];
        buf[0] = '\0';
        print_serial("[ACPI] AcpiOsAllocate failed\n");
    }
    return ptr;
}

void AcpiOsFree(void *Memory) {
    kfree(Memory);
}

void *AcpiOsMapMemory(ACPI_PHYSICAL_ADDRESS Where, ACPI_SIZE Length) {
    if (Length == 0) Length = 1;

    // Addresses in the first 3GB are already identity-mapped
    if (Where + Length <= 0xC0000000ULL) {
        return (void *)(uintptr_t)Where;
    }
    // APIC/MMIO region (0xF0000000..0xFFFFFFFF) is already identity-mapped (128 x 2MB)
    if (Where >= 0xF0000000ULL && Where + Length <= 0x100000000ULL) {
        return (void *)(uintptr_t)Where;
    }

    // For 0xC0000000..0xEFFFFFFF (e.g., PCIe ECAM/MMIO) or >4GB physical addresses:
    // Use paging_map_mmio (Linux ioremap equivalent) with a small cache so repeated
    // AML OperationRegion accesses do not exhaust MMIO virtual space.
    typedef struct {
        uint64_t phys_base;
        uint64_t size;
        void *virt_base;
    } acpi_mmio_cache_t;
    static acpi_mmio_cache_t s_mmio_cache[16];
    static int s_mmio_count = 0;

    uint64_t phys_aligned = Where & ~0xFFFULL;
    uint64_t page_off = Where & 0xFFFULL;
    uint64_t map_size = (page_off + Length + 0xFFFULL) & ~0xFFFULL;

    for (int i = 0; i < s_mmio_count; i++) {
        if (s_mmio_cache[i].phys_base <= phys_aligned &&
            s_mmio_cache[i].phys_base + s_mmio_cache[i].size >= phys_aligned + map_size) {
            uint64_t delta = Where - s_mmio_cache[i].phys_base;
            return (void *)((uintptr_t)s_mmio_cache[i].virt_base + delta);
        }
    }

    void *mapped = paging_map_mmio(phys_aligned, map_size);
    if (!mapped) return NULL;

    if (s_mmio_count < 16) {
        s_mmio_cache[s_mmio_count].phys_base = phys_aligned;
        s_mmio_cache[s_mmio_count].size = map_size;
        s_mmio_cache[s_mmio_count].virt_base = mapped;
        s_mmio_count++;
    }
    return (void *)((uintptr_t)mapped + page_off);
}

void AcpiOsUnmapMemory(void *LogicalAddress, ACPI_SIZE Size) {
    // We leave the mappings in place since they are needed for the lifetime of ACPICA
}

ACPI_STATUS AcpiOsGetPhysicalAddress(void *LogicalAddress, ACPI_PHYSICAL_ADDRESS *PhysicalAddress) {
    if (!LogicalAddress || !PhysicalAddress) return AE_BAD_PARAMETER;
    *PhysicalAddress = (ACPI_PHYSICAL_ADDRESS)LogicalAddress;
    return AE_OK;
}

// Spinlocks (Mapped to PureOS IRQ-safe spinlock_irq_t)
ACPI_STATUS AcpiOsCreateLock(ACPI_SPINLOCK *OutHandle) {
    if (!OutHandle) return AE_BAD_PARAMETER;
    spinlock_irq_t *lk = (spinlock_irq_t *)kmalloc(sizeof(spinlock_irq_t));
    if (!lk) {
        print_serial("[ACPI] AcpiOsCreateLock: kmalloc failed\n");
        return AE_NO_MEMORY;
    }
    spinlock_irq_init(lk);
    *OutHandle = (ACPI_SPINLOCK)lk;
    return AE_OK;
}

void AcpiOsDeleteLock(ACPI_SPINLOCK Handle) {
    if (Handle) kfree(Handle);
}

ACPI_CPU_FLAGS AcpiOsAcquireLock(ACPI_SPINLOCK Handle) {
    if (!Handle) return 0;
    spinlock_irq_t *lk = (spinlock_irq_t *)Handle;
    spinlock_irq_acquire(lk);
    return (ACPI_CPU_FLAGS)lk->rflags;
}

void AcpiOsReleaseLock(ACPI_SPINLOCK Handle, ACPI_CPU_FLAGS Flags) {
    if (!Handle) return;
    spinlock_irq_t *lk = (spinlock_irq_t *)Handle;
    lk->rflags = (uint64_t)Flags;
    spinlock_irq_release(lk);
}

// Semaphores (Atomic + bounded timeout)
ACPI_STATUS AcpiOsCreateSemaphore(UINT32 MaxUnits, UINT32 InitialUnits, ACPI_SEMAPHORE *OutHandle) {
    (void)MaxUnits;
    if (!OutHandle) return AE_BAD_PARAMETER;
    *OutHandle = kmalloc(sizeof(uint32_t));
    if (!*OutHandle) {
        print_serial("[ACPI] AcpiOsCreateSemaphore: kmalloc failed\n");
        return AE_NO_MEMORY;
    }
    __atomic_store_n((volatile uint32_t *)*OutHandle, InitialUnits, __ATOMIC_RELEASE);
    return AE_OK;
}

ACPI_STATUS AcpiOsDeleteSemaphore(ACPI_SEMAPHORE Handle) {
    if (Handle) kfree(Handle);
    return AE_OK;
}

ACPI_STATUS AcpiOsWaitSemaphore(ACPI_SEMAPHORE Handle, UINT32 Units, UINT16 Timeout) {
    if (!Handle) return AE_BAD_PARAMETER;
    if (Units == 0) return AE_OK;
    volatile uint32_t *sem = (volatile uint32_t *)Handle;
    uint64_t start_ms = get_timer_ms_hires();
    for (;;) {
        uint32_t cur = __atomic_load_n(sem, __ATOMIC_ACQUIRE);
        if (cur >= Units) {
            if (__atomic_compare_exchange_n(sem, &cur, cur - Units, 1,
                                            __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                return AE_OK;
            }
            continue;
        }
        if (Timeout == 0) return AE_TIME;
        if (Timeout != 0xFFFFU && (get_timer_ms_hires() - start_ms) >= (uint64_t)Timeout) {
            return AE_TIME;
        }
        __asm__ volatile("pause");
    }
}

ACPI_STATUS AcpiOsSignalSemaphore(ACPI_SEMAPHORE Handle, UINT32 Units) {
    if (!Handle) return AE_BAD_PARAMETER;
    __atomic_fetch_add((volatile uint32_t *)Handle, Units, __ATOMIC_RELEASE);
    return AE_OK;
}

// Threads & Scheduling
ACPI_THREAD_ID AcpiOsGetThreadId(void) {
    int id = get_current_task_id();
    return (id == -1) ? 1 : (ACPI_THREAD_ID)id;
}

ACPI_STATUS AcpiOsExecute(ACPI_EXECUTE_TYPE Type, ACPI_OSD_EXEC_CALLBACK Function, void *Context) {
    // PureOS task creation doesn't easily support args yet.
    // For now we'll run inline since this is early boot evaluation.
    // Ideally: create_user_process(...) but requires kernel thread wrapper.
    Function(Context);
    return AE_OK;
}

void AcpiOsWaitEventsComplete(void) { }

volatile int g_acpi_scheduler_ready = 0;

void AcpiOsSleep(UINT64 Milliseconds) {
    if (Milliseconds == 0) return;
    if (!g_acpi_scheduler_ready || Milliseconds <= 50) {
        UINT64 rem = Milliseconds;
        if (rem > 500) rem = 500;
        while (rem > 0) {
            UINT32 chunk = (rem > 50) ? 50 : (UINT32)rem;
            AcpiOsStall(chunk * 1000);
            rem -= chunk;
        }
        return;
    }
    uint32_t ticks = (uint32_t)((Milliseconds + 3) / 4); // 250 Hz timer -> 4ms/tick
    if (ticks == 0) ticks = 1;
    sleep(ticks);
}

void AcpiOsStall(UINT32 Microseconds) {
    if (Microseconds == 0) return;
    if (Microseconds >= 1000) {
        uint64_t start_ms = get_timer_ms_hires();
        uint64_t wait_ms = (Microseconds + 999) / 1000;
        uint64_t guard = 0;
        while ((get_timer_ms_hires() - start_ms) < wait_ms && guard++ < 50000000ULL) {
            __asm__ volatile("pause");
        }
        return;
    }
    for (volatile uint32_t i = 0; i < Microseconds * 100; i++) {
        __asm__ volatile("pause");
    }
}

// Hardware I/O
ACPI_STATUS AcpiOsReadPort(ACPI_IO_ADDRESS Address, UINT32 *Value, UINT32 Width) {
    if (Width == 8) *Value = inb(Address);
    else if (Width == 16) *Value = inw(Address);
    else if (Width == 32) *Value = inl(Address);
    return AE_OK;
}

ACPI_STATUS AcpiOsWritePort(ACPI_IO_ADDRESS Address, UINT32 Value, UINT32 Width) {
    if (Width == 8) outb(Address, Value);
    else if (Width == 16) outw(Address, Value);
    else if (Width == 32) outl(Address, Value);
    return AE_OK;
}

// PCI Configuration
ACPI_STATUS AcpiOsReadPciConfiguration(ACPI_PCI_ID *PciId, UINT32 Reg, UINT64 *Value, UINT32 Width) {
    if (Width == 8) *Value = pci_config_read_byte(PciId->Bus, PciId->Device, PciId->Function, Reg);
    else if (Width == 16) *Value = pci_config_read_word(PciId->Bus, PciId->Device, PciId->Function, Reg);
    else if (Width == 32) *Value = pci_config_read_dword(PciId->Bus, PciId->Device, PciId->Function, Reg);
    return AE_OK;
}

ACPI_STATUS AcpiOsWritePciConfiguration(ACPI_PCI_ID *PciId, UINT32 Reg, UINT64 Value, UINT32 Width) {
    if (!PciId) return AE_BAD_PARAMETER;
    if (Width == 8) {
        pci_config_write_byte((uint8_t)PciId->Bus, (uint8_t)PciId->Device,
                              (uint8_t)PciId->Function, (uint8_t)Reg, (uint8_t)Value);
    } else if (Width == 16) {
        pci_config_write_word((uint8_t)PciId->Bus, (uint8_t)PciId->Device,
                              (uint8_t)PciId->Function, (uint8_t)Reg, (uint16_t)Value);
    } else if (Width == 32) {
        pci_config_write_dword((uint8_t)PciId->Bus, (uint8_t)PciId->Device,
                               (uint8_t)PciId->Function, (uint8_t)Reg, (uint32_t)Value);
    }
    return AE_OK;
}

// Memory Access
ACPI_STATUS AcpiOsReadMemory(ACPI_PHYSICAL_ADDRESS Address, UINT64 *Value, UINT32 Width) {
    if (!Value) return AE_BAD_PARAMETER;
    void *mapped = AcpiOsMapMemory(Address, Width / 8);
    if (!mapped) return AE_NO_MEMORY;
    if (Width == 8) *Value = *(volatile uint8_t*)mapped;
    else if (Width == 16) *Value = *(volatile uint16_t*)mapped;
    else if (Width == 32) *Value = *(volatile uint32_t*)mapped;
    else if (Width == 64) *Value = *(volatile uint64_t*)mapped;
    else return AE_BAD_PARAMETER;
    return AE_OK;
}

ACPI_STATUS AcpiOsWriteMemory(ACPI_PHYSICAL_ADDRESS Address, UINT64 Value, UINT32 Width) {
    void *mapped = AcpiOsMapMemory(Address, Width / 8);
    if (!mapped) return AE_NO_MEMORY;
    if (Width == 8) *(volatile uint8_t*)mapped = (uint8_t)Value;
    else if (Width == 16) *(volatile uint16_t*)mapped = (uint16_t)Value;
    else if (Width == 32) *(volatile uint32_t*)mapped = (uint32_t)Value;
    else if (Width == 64) *(volatile uint64_t*)mapped = (uint64_t)Value;
    else return AE_BAD_PARAMETER;
    return AE_OK;
}

// Miscellaneous
BOOLEAN AcpiOsReadable(void *Pointer, ACPI_SIZE Length) {
    return (Pointer != NULL && Length > 0) ? TRUE : FALSE;
}
BOOLEAN AcpiOsWritable(void *Pointer, ACPI_SIZE Length) {
    return (Pointer != NULL && Length > 0) ? TRUE : FALSE;
}

UINT64 AcpiOsGetTimer(void) {
    return get_timer_ms_hires() * 10000; // Return in 100ns units
}

ACPI_STATUS AcpiOsSignal(UINT32 Function, void *Info) { return AE_OK; }
ACPI_STATUS AcpiOsEnterSleep(UINT8 SleepState, UINT32 RegaValue, UINT32 RegbValue) { return AE_OK; }

// Interrupts (Not heavily needed for _OSC evaluation alone)
ACPI_STATUS AcpiOsInstallInterruptHandler(UINT32 InterruptNumber, ACPI_OSD_HANDLER ServiceRoutine, void *Context) { return AE_OK; }
ACPI_STATUS AcpiOsRemoveInterruptHandler(UINT32 InterruptNumber, ACPI_OSD_HANDLER ServiceRoutine) { return AE_OK; }

// Debug output
void AcpiOsVprintf(const char *Format, va_list Args) {
    char tmp[256];
    vsnprintf(tmp, sizeof(tmp), Format, Args);
    print_serial(tmp);
}

void ACPI_INTERNAL_VAR_XFACE AcpiOsPrintf(const char *Format, ...) {
    va_list Args;
    va_start(Args, Format);
    AcpiOsVprintf(Format, Args);
    va_end(Args);
}
