#include "uefi.h"

static EFI_SYSTEM_TABLE *ST;
static EFI_BOOT_SERVICES *BS;

static void outb(UINT16 port, UINT8 val) {
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

static UINT8 inb(UINT16 port) {
    UINT8 val;
    __asm__ volatile ("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

void Print(CHAR16 *str) {
    ST->ConOut->OutputString(ST->ConOut, str);
    for (UINTN i = 0; str[i] != 0; i++) {
        while (!(inb(0x3F8 + 5) & 0x20)) ;
        outb(0x3F8, (UINT8)(str[i] & 0xFF));
    }
}

static UINT8 mapbuf[0x10000] __attribute__((aligned(8)));

EFI_STATUS EFIAPI efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    ST = SystemTable;
    BS = SystemTable->BootServices;
    BS->SetWatchdogTimer(0, 0, 0, NULL);

    Print(L"MIN EBS TEST\r\n");

    UINTN mapSize = sizeof(mapbuf);
    UINTN mapKey = 0;
    UINTN descSize = 0;
    UINT32 descVersion = 0;
    EFI_MEMORY_DESCRIPTOR *mmap = (EFI_MEMORY_DESCRIPTOR *)mapbuf;

    BS->GetMemoryMap(&mapSize, mmap, &mapKey, &descSize, &descVersion);
    Print(L"PRE-GMM2\r\n");
    BS->GetMemoryMap(&mapSize, mmap, &mapKey, &descSize, &descVersion);

    EFI_STATUS status = BS->ExitBootServices(ImageHandle, mapKey);
    Print(L"EBS RETURNED\r\n");
    if (EFI_ERROR(status)) {
        Print(L"EBS FAIL\r\n");
        while(1);
    }

    // Direct serial write still works after EBS (raw port I/O).
    Print(L"EBS DONE\r\n");
    while(1);
    return EFI_SUCCESS;
}
