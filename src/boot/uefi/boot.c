#include "uefi.h"
#include "../boot_info.h"

// Simple memcpy and memset for bootloader
void *memcpy(void *dest, const void *src, UINTN n) {
    UINT8 *d = (UINT8*)dest;
    const UINT8 *s = (const UINT8*)src;
    for (UINTN i = 0; i < n; i++) d[i] = s[i];
    return dest;
}

void *memset(void *s, int c, UINTN n) {
    UINT8 *p = (UINT8*)s;
    for (UINTN i = 0; i < n; i++) p[i] = (UINT8)c;
    return s;
}

int memcmp(const void *s1, const void *s2, UINTN n) {
    const UINT8 *p1 = (const UINT8*)s1;
    const UINT8 *p2 = (const UINT8*)s2;
    for (UINTN i = 0; i < n; i++) {
        if (p1[i] != p2[i]) return p1[i] - p2[i];
    }
    return 0;
}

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
    // Also echo to COM1 (0x3F8) so VM serial logs capture bootloader progress.
    for (UINTN i = 0; str[i] != 0; i++) {
        while (!(inb(0x3F8 + 5) & 0x20)) ;
        outb(0x3F8, (UINT8)(str[i] & 0xFF));
    }
}

// Raw serial write, safe to use AFTER ExitBootServices (no boot services).
static void SerialPrint(CHAR16 *str) {
    for (UINTN i = 0; str[i] != 0; i++) {
        while (!(inb(0x3F8 + 5) & 0x20)) ;
        outb(0x3F8, (UINT8)(str[i] & 0xFF));
    }
}

// ELF header for checking
typedef struct {
    UINT8  e_ident[16];
    UINT16 e_type;
    UINT16 e_machine;
    UINT32 e_version;
    UINT64 e_entry;
    UINT64 e_phoff;
    UINT64 e_shoff;
    UINT32 e_flags;
    UINT16 e_ehsize;
    UINT16 e_phentsize;
    UINT16 e_phnum;
    UINT16 e_shentsize;
    UINT16 e_shnum;
    UINT16 e_shstrndx;
} Elf64_Ehdr;

// Setup Page Tables for kernel
// PML4 -> PDPT -> PD
// Identity maps first 3GB, and maps 0xC0000000 to 0x0
static void SetupPaging(EFI_PHYSICAL_ADDRESS *pml4_out, EFI_PHYSICAL_ADDRESS kernelAddr) {
    EFI_PHYSICAL_ADDRESS pml4 = 0x3FFFFFFF; // Max address below 1GB
    EFI_PHYSICAL_ADDRESS pdpt, pd_0, pd_1, pd_2, pd_high;
    EFI_PHYSICAL_ADDRESS pd_4, pd_5, pd_6, pd_7;
    
    // Allocate 10 pages below 1GB so they are identity mapped.
    // pml4, pdpt, pd_0 (0-1GB), pd_1 (1-2GB), pd_2 (2-3GB), pd_high (kernel),
    // and pd_4..pd_7 (4-8GB physical memory)
    EFI_STATUS st = BS->AllocatePages(AllocateMaxAddress, EfiLoaderData, 10, &pml4);
    if (EFI_ERROR(st)) {
        Print(L"Failed to allocate page tables!\r\n");
        while(1);
    }
    
    pdpt    = pml4 + 0x1000;
    pd_0    = pml4 + 0x2000;
    pd_1    = pml4 + 0x3000;
    pd_2    = pml4 + 0x4000;
    pd_high = pml4 + 0x5000;
    pd_4    = pml4 + 0x6000;
    pd_5    = pml4 + 0x7000;
    pd_6    = pml4 + 0x8000;
    pd_7    = pml4 + 0x9000;
    
    memset((void*)pml4, 0, 0xA000);
    
    // Link PML4 -> PDPT
    ((UINT64*)pml4)[0] = pdpt | 0x3;
    
    // Link PDPT -> PD_0 (0-1GB), PD_1 (1-2GB), PD_2 (2-3GB)
    ((UINT64*)pdpt)[0] = pd_0 | 0x3;
    ((UINT64*)pdpt)[1] = pd_1 | 0x3;
    ((UINT64*)pdpt)[2] = pd_2 | 0x3;
    
    // Link PDPT -> PD_high (for 0xC0000000 -> PDPT[3])
    ((UINT64*)pdpt)[3] = pd_high | 0x3;

    // Link PDPT -> PD_4..PD_7 (4GB to 8GB physical identity map like Haiku OS)
    ((UINT64*)pdpt)[4] = pd_4 | 0x3;
    ((UINT64*)pdpt)[5] = pd_5 | 0x3;
    ((UINT64*)pdpt)[6] = pd_6 | 0x3;
    ((UINT64*)pdpt)[7] = pd_7 | 0x3;
    
    // Identity map 0-3GB (3 * 512 * 2MB)
    for (int i = 0; i < 512; i++) {
        ((UINT64*)pd_0)[i] = ((UINT64)i * 0x200000) | 0x83;           // 0-1GB
        ((UINT64*)pd_1)[i] = ((UINT64)(512 + i) * 0x200000) | 0x83;   // 1-2GB
        ((UINT64*)pd_2)[i] = ((UINT64)(1024 + i) * 0x200000) | 0x83;  // 2-3GB
    }

    // Identity map 4-8GB (4 * 512 * 2MB)
    for (int i = 0; i < 512; i++) {
        ((UINT64*)pd_4)[i] = ((UINT64)(2048 + i) * 0x200000) | 0x83;  // 4-5GB
        ((UINT64*)pd_5)[i] = ((UINT64)(2560 + i) * 0x200000) | 0x83;  // 5-6GB
        ((UINT64*)pd_6)[i] = ((UINT64)(3072 + i) * 0x200000) | 0x83;  // 6-7GB
        ((UINT64*)pd_7)[i] = ((UINT64)(3584 + i) * 0x200000) | 0x83;  // 7-8GB
    }
    
    // Map 0xC0000000 to the kernel's physical base (kernelAddr - 0x100000)
    EFI_PHYSICAL_ADDRESS base_phys = kernelAddr - 0x100000;
    for (int i = 0; i < 512; i++) {
        ((UINT64*)pd_high)[i] = (base_phys + i * 0x200000) | 0x83;
    }
    
    // LFB mapped at 0xE0000000 (PDPT[3], PD index 256)
    // Map 32MB starting from LFB base with Write-Combining (PWT=1, bit 3)
    boot_info_t *info = (boot_info_t *)BOOT_INFO_ADDR;
    UINT64 lfb = ((UINT64)info->fb_addr_hi << 32) | info->fb_addr_lo;
    UINT64 lfb_aligned = lfb & ~((UINT64)0x1FFFFF);
    for (int i = 0; i < 16; i++) { // 16 * 2MB = 32MB
        ((UINT64*)pd_high)[256 + i] = (lfb_aligned + i * 0x200000) | 0x8B; // 0x83 | 0x08 (PWT for WC)
    }

    // Configure IA32_PAT MSR (0x277) early so LFB writes burst across PCIe
    UINT32 pat_lo = 0x00070106;
    UINT32 pat_hi = 0x00070106;
    __asm__ volatile("wrmsr" : : "a"(pat_lo), "d"(pat_hi), "c"(0x277));

    *pml4_out = pml4;
}

// Map an arbitrary physical range with 2MB pages into the bootloader's PML4.
// Needed because OVMF may load BOOTX64.EFI above 1GB (e.g. ~5GB on 8GB
// machines); after we switch CR3 to our own tables, the tail of efi_main
// (the jump into the kernel) must still be executable.
static void MapImageRegion(EFI_PHYSICAL_ADDRESS pml4, UINT64 imageBase,
                           UINT64 imageSize) {
    if (imageBase == 0 || imageSize == 0)
        return;

    UINT64 start = imageBase & ~((UINT64)0x1FFFFF);
    UINT64 end = (imageBase + imageSize + 0x1FFFFF) & ~((UINT64)0x1FFFFF);

    UINT64 *pml4e = (UINT64 *)(UINTN)pml4;

    for (UINT64 addr = start; addr < end; addr += 0x200000) {
        UINT64 pml4_idx = (addr >> 39) & 0x1FF;
        UINT64 pdpt_idx = (addr >> 30) & 0x1FF;
        UINT64 pd_idx = (addr >> 21) & 0x1FF;

        if ((pml4e[pml4_idx] & 1) == 0) {
            EFI_PHYSICAL_ADDRESS p = 0;
            if (EFI_ERROR(BS->AllocatePages(AllocateAnyPages, EfiLoaderData, 2, &p)))
                return;
            memset((void *)(UINTN)p, 0, 0x2000);
            pml4e[pml4_idx] = p | 0x3;
        }

        UINT64 pdpt = pml4e[pml4_idx] & ~((UINT64)0xFFF);
        UINT64 *pdpte = (UINT64 *)(UINTN)pdpt;
        if ((pdpte[pdpt_idx] & 1) == 0) {
            EFI_PHYSICAL_ADDRESS p = 0;
            if (EFI_ERROR(BS->AllocatePages(AllocateAnyPages, EfiLoaderData, 1, &p)))
                return;
            memset((void *)(UINTN)p, 0, 0x1000);
            pdpte[pdpt_idx] = p | 0x3;
        }

        UINT64 pd = pdpte[pdpt_idx] & ~((UINT64)0xFFF);
        UINT64 *pde = (UINT64 *)(UINTN)pd;
        pde[pd_idx] = (addr & ~((UINT64)0x1FFFFF)) | 0x83; // Present, RW, 2MB
    }
}

// MBR partition table entry (32 bytes)
typedef struct {
    UINT8  boot_indicator;
    UINT8  start_chs[3];
    UINT8  sys_id;
    UINT8  end_chs[3];
    UINT32 start_lba;
    UINT32 total_sectors;
} __attribute__((packed)) MBR_ENTRY;

// Try to load the PureOS data partition from a BlockIO disk into low RAM.
// The disk is identified by its MBR: it must contain an ESP (0xEF) AND a large
// FAT32 data partition (0x0C/0x0B). Returns 1 on success, 0 on failure.
static int TryLoadDataFromDisk(EFI_BLOCK_IO_PROTOCOL *bio, boot_info_t *info) {
    EFI_BLOCK_IO_MEDIA *m = bio->Media;
    if (!m) return 0;
    if (!m->MediaPresent) return 0;
    if (m->LastBlock < 1) return 0;

    UINT32 bsize = m->BlockSize;
    if (bsize < 512) return 0;

    UINT64 data_lba = 0;
    UINT64 data_sectors = 0;

    if (m->LogicalPartition) {
        UINT64 size = (m->LastBlock + 1) * bsize;
        if (size > (64ULL * 1024 * 1024) && size <= (2048ULL * 1024 * 1024)) {
            data_lba = 0;
            data_sectors = m->LastBlock + 1;
        } else {
            return 0; // Too small (e.g. ESP) or too large.
        }
    } else {
        // This is a raw disk handle. Read LBA 0 (MBR) to find the partition.
        UINT8 *first_block = NULL;
        if (EFI_ERROR(BS->AllocatePool(EfiLoaderData, bsize, (VOID **)&first_block))) { Print(L"  -> Alloc first_block failed\r\n"); return 0; }
        if (EFI_ERROR(bio->ReadBlocks(bio, m->MediaId, 0, bsize, first_block))) {
            BS->FreePool(first_block);
            Print(L"  -> ReadBlocks failed\r\n");
            return 0;
        }
        if (!(first_block[510] == 0x55 && first_block[511] == 0xAA)) {
            BS->FreePool(first_block);
            Print(L"  -> No 55AA on MBR\r\n");
            return 0;
        }

        MBR_ENTRY *entries = (MBR_ENTRY *)(first_block + 446);
        int has_esp = 0;
        for (int e = 0; e < 4; e++) {
            if (entries[e].sys_id == 0xEF) has_esp = 1;
            if ((entries[e].sys_id == 0x0C || entries[e].sys_id == 0x0B || entries[e].sys_id == 0x06 || entries[e].sys_id == 0x0E) &&
                entries[e].total_sectors > (64 * 1024 * 1024 / 512) &&
                entries[e].total_sectors <= (2048U * 1024 * 1024 / 512)) {
                if (entries[e].total_sectors > data_sectors) {
                    data_lba = entries[e].start_lba;
                    data_sectors = entries[e].total_sectors;
                }
            }
        }
        BS->FreePool(first_block);

        if (!has_esp || data_lba == 0) {
            Print(L"  -> No ESP or Data in MBR\r\n");
            return 0;
        }
    }

    // Now verify the partition actually has a valid VBR (FAT32)
    UINT8 *vbr_block = NULL;
    if (EFI_ERROR(BS->AllocatePool(EfiLoaderData, bsize, (VOID **)&vbr_block))) { Print(L"  -> Alloc VBR failed\r\n"); return 0; }
    if (EFI_ERROR(bio->ReadBlocks(bio, m->MediaId, data_lba, bsize, vbr_block))) {
        BS->FreePool(vbr_block);
        Print(L"  -> Read VBR failed\r\n");
        return 0;
    }
    if (!(vbr_block[510] == 0x55 && vbr_block[511] == 0xAA)) {
        BS->FreePool(vbr_block);
        Print(L"  -> No 55AA on VBR\r\n");
        return 0;
    }
    UINT16 bps = *(UINT16 *)&vbr_block[11];
    BS->FreePool(vbr_block);

    if (bps != 512 && bps != 4096 && bps != 2048) {
        Print(L"  -> Bad bps in VBR\r\n");
        return 0;
    }

    // Allocate memory for the data partition (just below 1GB if possible)
    UINTN bytes = (UINTN)data_sectors * 512;
    UINTN pages = (bytes + 0xFFF) / 0x1000;

    // Load into a low address (<1GB) so the kernel's identity map can read it.
    EFI_PHYSICAL_ADDRESS addr = 0x3FFFFFFF; // Max address below 1GB
    EFI_STATUS st = BS->AllocatePages(AllocateMaxAddress, EfiLoaderData, pages, &addr);
    if (EFI_ERROR(st)) {
        Print(L"  -> AllocatePages failed for Data Partition!\r\n");
        return 0;
    }

    // Read the whole partition in 4MB chunks (robust on odd controllers).
    int ok = 1;
        UINT8 *dst = (UINT8 *)(UINTN)addr;
        UINTN remain = bytes;
        EFI_LBA lba = data_lba;
        while (remain) {
            UINTN chunk = remain > (4 * 1024 * 1024) ? (4 * 1024 * 1024) : remain;
            if (EFI_ERROR(bio->ReadBlocks(bio, m->MediaId, lba, chunk, dst))) {
                ok = 0;
                break;
            }
            lba += chunk / 512;
            dst += chunk;
            remain -= chunk;
        }
        if (!ok) {
            BS->FreePages(addr, pages);
            return 0;
        }

        info->data_addr_lo = (UINT32)addr;
        info->data_addr_hi = (UINT32)(addr >> 32);
        info->data_size = (UINT32)bytes;
        info->data_present = 1;
        return 1;
}

// Load the PureOS data partition into RAM. First try the disk we booted from
// (walk up the boot device path to its parent disk), then fall back to scanning
// every BlockIO disk. This is what makes real-hardware USB boot work: the
// kernel has no USB storage driver, so the bootloader hands it the data
// partition in RAM instead.
static void LoadDataPartition(EFI_HANDLE ImageHandle, boot_info_t *info) {
    EFI_GUID blockIoGuid = EFI_BLOCK_IO_PROTOCOL_GUID;
    EFI_GUID loadedImageGuid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_GUID devicePathGuid = EFI_DEVICE_PATH_PROTOCOL_GUID;

    Print(L"[LDP] Start\r\n");

    // 1. Boot device's parent disk, found via its device path.
    EFI_LOADED_IMAGE_PROTOCOL *li = NULL;
    if (!EFI_ERROR(BS->HandleProtocol(ImageHandle, &loadedImageGuid, (VOID **)&li)) && li) {
        Print(L"[LDP] Got LoadedImage\r\n");
        EFI_DEVICE_PATH_PROTOCOL *bootPath = NULL;
        if (!EFI_ERROR(BS->HandleProtocol(li->DeviceHandle, &devicePathGuid, (VOID **)&bootPath)) && bootPath) {
            Print(L"[LDP] Got DevicePath\r\n");
            // Walk to the end of the path.
            UINT8 *cur = (UINT8 *)bootPath;
            while (cur[0] != 0x7F) {  // 0x7F = End-of-Device-Path node
                UINT16 len = cur[2] | (cur[3] << 8);
                if (len == 0) break; // safety
                cur += len;
            }
            // 'cur' is the End node. Truncate before the last real node (the
            // ESP partition) so we address the whole disk.
            UINT8 *last = (UINT8 *)bootPath;
            UINT8 *it = last;
            while (it[0] != 0x7F) {
                last = it;
                UINT16 len = it[2] | (it[3] << 8);
                if (len == 0) break; // safety
                it += len;
            }
            UINTN prefix_len = (UINTN)(last - (UINT8 *)bootPath);
            UINT8 *truncated = NULL;
            if (prefix_len > 0 &&
                !EFI_ERROR(BS->AllocatePool(EfiLoaderData, prefix_len + 4, (VOID **)&truncated))) {
                memcpy(truncated, bootPath, prefix_len);
                truncated[prefix_len] = 0x7F;
                truncated[prefix_len + 1] = 0xFF;
                truncated[prefix_len + 2] = 4;
                truncated[prefix_len + 3] = 0;

                EFI_DEVICE_PATH_PROTOCOL *dp = (EFI_DEVICE_PATH_PROTOCOL *)truncated;
                EFI_HANDLE diskHandle = NULL;
                if (!EFI_ERROR(BS->LocateDevicePath(&blockIoGuid, &dp, &diskHandle))) {
                    Print(L"[LDP] LocateDevicePath OK\r\n");
                    EFI_BLOCK_IO_PROTOCOL *bio = NULL;
                    if (!EFI_ERROR(BS->HandleProtocol(diskHandle, &blockIoGuid, (VOID **)&bio)) && bio) {
                        Print(L"[LDP] Trying boot disk...\r\n");
                        if (TryLoadDataFromDisk(bio, info)) {
                            BS->FreePool(truncated);
                            Print(L"Data partition loaded from boot disk.\r\n");
                            return;
                        }
                        Print(L"[LDP] Boot disk failed\r\n");
                    }
                }
                BS->FreePool(truncated);
            }
        }
    }

    // 2. Fallback: scan all BlockIO handles for a disk with the PureOS MBR.
    Print(L"[LDP] Scanning all handles...\r\n");
    UINTN handleCount = 0;
    EFI_HANDLE *handles = NULL;
    EFI_STATUS lhbStatus = BS->LocateHandleBuffer(ByProtocol, &blockIoGuid, NULL, &handleCount, &handles);
    if (!EFI_ERROR(lhbStatus)) {
        Print(L"[LDP] Found handles\r\n");
        for (UINTN i = 0; i < handleCount; i++) {
            EFI_BLOCK_IO_PROTOCOL *bio = NULL;
            if (EFI_ERROR(BS->HandleProtocol(handles[i], &blockIoGuid, (VOID **)&bio)) || !bio)
                continue;
            Print(L"[LDP] Try handle\r\n");
            if (TryLoadDataFromDisk(bio, info)) {
                Print(L"Data partition loaded from scanned disk.\r\n");
                BS->FreePool(handles);
                return;
            }
        }
        BS->FreePool(handles);
    } else {
        Print(L"[LDP] LocateHandleBuffer FAILED\r\n");
    }

    Print(L"WARNING: No PureOS data partition found; relying on kernel disk scan.\r\n");
}

// 64-bit GDT
static UINT64 gdt[] = {
    0, // Null
    0x00209A0000000000, // 64-bit Code
    0x0000920000000000  // 64-bit Data
};

struct {
    UINT16 limit;
    UINT64 base;
} __attribute__((packed)) gdtr = {
    sizeof(gdt) - 1,
    (UINT64)gdt
};

EFI_STATUS EFIAPI efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    ST = SystemTable;
    BS = SystemTable->BootServices;
    
    // Disable watchdog
    BS->SetWatchdogTimer(0, 0, 0, NULL);
    
    Print(L"PureOS UEFI Bootloader starting...\r\n");
    
    // 1. Setup GOP (imitate Linux gop.c: prioritize ConOut device handle across multi-GPU adapters)
    EFI_GUID gopGuid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
    EFI_GUID conOutGuid = { 0xd3b36f2c, 0xd551, 0x11d4, { 0x9a, 0x46, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
    EFI_STATUS status;

    UINTN gopCount = 0;
    EFI_HANDLE *gopHandles = NULL;
    status = BS->LocateHandleBuffer(ByProtocol, &gopGuid, NULL, &gopCount, &gopHandles);
    if (!EFI_ERROR(status) && gopHandles && gopCount > 0) {
        // Prioritize GOP handle that also supports ConsoleOut (active display)
        for (UINTN i = 0; i < gopCount; i++) {
            VOID *dummy = NULL;
            if (!EFI_ERROR(BS->HandleProtocol(gopHandles[i], &conOutGuid, &dummy))) {
                if (!EFI_ERROR(BS->HandleProtocol(gopHandles[i], &gopGuid, (VOID **)&gop)) && gop) {
                    break;
                }
            }
        }
        // If no ConOut match, try ConsoleOutHandle from SystemTable
        if (!gop && ST->ConsoleOutHandle) {
            BS->HandleProtocol(ST->ConsoleOutHandle, &gopGuid, (VOID **)&gop);
        }
        // Fall back to first available GOP handle
        if (!gop) {
            BS->HandleProtocol(gopHandles[0], &gopGuid, (VOID **)&gop);
        }
        BS->FreePool(gopHandles);
    }

    // Fall back to LocateProtocol if LocateHandleBuffer was unavailable
    if (!gop) {
        status = BS->LocateProtocol(&gopGuid, NULL, (VOID **)&gop);
        if (EFI_ERROR(status) || !gop) {
            Print(L"Failed to locate GOP\r\n");
            while(1);
        }
    }
    
    UINT32 bestMode = gop->Mode->Mode;
    UINT32 bestPrefIdx = 0xFFFFFFFFU;
    UINT32 bestCappedW = 0;
    UINT32 bestCappedMode = 0;
    UINT64 bestHiDpiPixels = 0xFFFFFFFFFFFFFFFFULL;
    UINT32 bestHiDpiMode = 0;
    int haveCapped = 0;
    int haveHiDpi = 0;
    UINTN sizeOfInfo;
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info_gop;

    // Preferred 16:9 / laptop software-compositing resolutions in strict priority order.
    // Prevents 16:10 / 4K laptops from falling back to the widest 2.5K-4K mode.
    static const struct { UINT32 w, h; } preferred[] = {
        { 1920, 1080 }, { 1366, 768 }, { 1280, 720 }, { 1920, 1000 }
    };

    for (UINT32 i = 0; i < gop->Mode->MaxMode; i++) {
        status = gop->QueryMode(gop, i, &sizeOfInfo, &info_gop);
        if (EFI_ERROR(status) || !info_gop) continue;

        // Skip PixelBltOnly (3) and invalid pixel formats (>= 4): no linear FrameBufferBase.
        if ((UINT32)info_gop->PixelFormat >= 3U) continue;

        UINT32 w = info_gop->HorizontalResolution;
        UINT32 h = info_gop->VerticalResolution;
        if (w < 800 || h < 600) continue;

        for (UINT32 p = 0; p < sizeof(preferred) / sizeof(preferred[0]); p++) {
            if (w == preferred[p].w && h == preferred[p].h) {
                if (p < bestPrefIdx) {
                    bestPrefIdx = p;
                    bestMode = i;
                }
                break;
            }
        }

        if (w <= 1920 && h <= 1200) {
            if (!haveCapped || w > bestCappedW) {
                bestCappedW = w;
                bestCappedMode = i;
                haveCapped = 1;
            }
        } else {
            UINT64 pixels = (UINT64)w * (UINT64)h;
            if (!haveHiDpi || pixels < bestHiDpiPixels) {
                bestHiDpiPixels = pixels;
                bestHiDpiMode = i;
                haveHiDpi = 1;
            }
        }
    }

    if (bestPrefIdx == 0xFFFFFFFFU) {
        if (haveCapped) {
            bestMode = bestCappedMode;
        } else if (haveHiDpi) {
            bestMode = bestHiDpiMode;
        }
    }

    if (bestMode != gop->Mode->Mode) {
        gop->SetMode(gop, bestMode);
    }
    
    // Populate boot_info_t at 0x6000
    EFI_PHYSICAL_ADDRESS boot_info_phys = BOOT_INFO_ADDR;
    BS->AllocatePages(AllocateAddress, EfiLoaderData, 1, &boot_info_phys);
    boot_info_t *boot_info = (boot_info_t *)BOOT_INFO_ADDR;
    memset(boot_info, 0, sizeof(boot_info_t));
    boot_info->magic = BOOT_INFO_MAGIC;
    boot_info->boot_method = BOOT_METHOD_UEFI;
    boot_info->fb_addr_lo = (UINT32)gop->Mode->FrameBufferBase;
    boot_info->fb_addr_hi = (UINT32)(gop->Mode->FrameBufferBase >> 32);
    boot_info->fb_width = gop->Mode->Info->HorizontalResolution;
    boot_info->fb_height = gop->Mode->Info->VerticalResolution;
    boot_info->fb_pitch = gop->Mode->Info->PixelsPerScanLine * 4;
    boot_info->fb_bpp = 32;

    // Record GOP pixel format & color channel masks (imitate Linux gop.c)
    boot_info->fb_pixel_format = (UINT32)gop->Mode->Info->PixelFormat;
    if (gop->Mode->Info->PixelFormat == PixelBitMask) {
        boot_info->fb_red_mask = gop->Mode->Info->PixelInformation.RedMask;
        boot_info->fb_green_mask = gop->Mode->Info->PixelInformation.GreenMask;
        boot_info->fb_blue_mask = gop->Mode->Info->PixelInformation.BlueMask;
    } else if (gop->Mode->Info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor) {
        boot_info->fb_red_mask = 0x00FF0000;
        boot_info->fb_green_mask = 0x0000FF00;
        boot_info->fb_blue_mask = 0x000000FF;
    } else {
        boot_info->fb_red_mask = 0x000000FF;
        boot_info->fb_green_mask = 0x0000FF00;
        boot_info->fb_blue_mask = 0x00FF0000;
    }

    // Search for ACPI RSDP in UEFI Configuration Table
    EFI_GUID acpi_20_guid = { 0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 } };
    EFI_GUID acpi_10_guid = { 0xeb9d2d30, 0x2d88, 0x11d3, { 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
    
    for (UINTN i = 0; i < ST->NumberOfTableEntries; i++) {
        EFI_GUID *guid = &ST->ConfigurationTable[i].VendorGuid;
        if (memcmp(guid, &acpi_20_guid, sizeof(EFI_GUID)) == 0) {
            boot_info->rsdp_addr = (UINT64)ST->ConfigurationTable[i].VendorTable;
            break; // 2.0 is preferred
        }
        if (memcmp(guid, &acpi_10_guid, sizeof(EFI_GUID)) == 0) {
            boot_info->rsdp_addr = (UINT64)ST->ConfigurationTable[i].VendorTable;
        }
    }

    Print(L"GOP framebuffer configured (UEFI boot method).\r\n");
    
    // 2. Load KERNEL.BIN
    EFI_GUID loadedImageGuid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_LOADED_IMAGE_PROTOCOL *loadedImage;
    BS->HandleProtocol(ImageHandle, &loadedImageGuid, (VOID **)&loadedImage);
    
    EFI_GUID sfspGuid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *sfsp;
    BS->HandleProtocol(loadedImage->DeviceHandle, &sfspGuid, (VOID **)&sfsp);
    
    EFI_FILE_PROTOCOL *root;
    sfsp->OpenVolume(sfsp, &root);
    
    EFI_FILE_PROTOCOL *kernelFile;
    CHAR16 *kernelPath = L"KERNEL.BIN";
    status = root->Open(root, &kernelFile, kernelPath, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(status)) {
        Print(L"Failed to open KERNEL.BIN\r\n");
        while(1);
    }
    
    // Find a free 32MB chunk for the kernel that is aligned correctly relative to 0x100000
    // so that 2MB huge pages map it cleanly to 0xC0100000
    EFI_PHYSICAL_ADDRESS kernelAddr = 0;
    for (int i = 0; i < 256; i++) {
        EFI_PHYSICAL_ADDRESS try_addr = 0x100000 + (UINT64)i * 0x200000;
        EFI_STATUS st = BS->AllocatePages(AllocateAddress, EfiLoaderData, 8192, &try_addr);
        if (!EFI_ERROR(st)) {
            kernelAddr = try_addr;
            break;
        }
    }
    if (kernelAddr == 0) {
        Print(L"Failed to allocate memory for KERNEL.BIN\r\n");
        while(1);
    }
    
    UINTN bufferSize = 32 * 1024 * 1024;
    status = kernelFile->Read(kernelFile, &bufferSize, (VOID*)kernelAddr);
    if (EFI_ERROR(status)) {
        Print(L"Failed to read KERNEL.BIN\r\n");
        while(1);
    }
    kernelFile->Close(kernelFile);
    
    Print(L"Kernel loaded.\r\n");

    // Setup Page Tables FIRST so any allocations happen before we capture the
    // final memory map key (ExitBootServices requires a fresh key).
    EFI_PHYSICAL_ADDRESS pml4;
    SetupPaging(&pml4, kernelAddr);

    // OVMF may have loaded BOOTX64.EFI above 1GB. Map our own image so the
    // code after the CR3 switch (the jump to the kernel) stays executable.
    if (loadedImage && loadedImage->ImageBase && loadedImage->ImageSize)
        MapImageRegion(pml4, (UINT64)loadedImage->ImageBase, loadedImage->ImageSize);

    // Also map the current UEFI stack region into pml4 so the stack remains valid during the transition
    UINT64 current_rsp = 0;
    __asm__ volatile ("mov %%rsp, %0" : "=r"(current_rsp));
    if (current_rsp > 0x200000)
        MapImageRegion(pml4, (current_rsp - 0x200000) & ~((UINT64)0x1FFFFF), 0x400000);

    // Load the data partition into RAM (allocations mark it EfiLoaderData in
    // the memory map below, so the kernel heap won't collide with it).
    LoadDataPartition(ImageHandle, boot_info);

    // Memory map.
    UINTN mapSize = 0;
    UINTN mapKey = 0;
    UINTN descSize = 0;
    UINT32 descVersion = 0;
    EFI_MEMORY_DESCRIPTOR *mmap = NULL;

    BS->GetMemoryMap(&mapSize, mmap, &mapKey, &descSize, &descVersion);
    mapSize += descSize * 8;

    // Allocate the map buffer at a fixed LOW address so the kernel can read it
    // through its 1GB identity map. Pool allocations can land above 1GB on
    // machines with lots of RAM, which the kernel could not dereference.
    EFI_PHYSICAL_ADDRESS mapAddr = 0;
    UINTN mapPages = (mapSize + 0xFFF) / 0x1000;
    if (mapPages < 64) mapPages = 64; // 256KB is plenty
    EFI_PHYSICAL_ADDRESS candidates[] = { 0x3000000, 0x2800000, 0x2000000, 0x1800000, 0x1000000 };
    for (int i = 0; i < 5; i++) {
        EFI_PHYSICAL_ADDRESS addr = candidates[i];
        EFI_STATUS st = BS->AllocatePages(AllocateAddress, EfiLoaderData, mapPages, &addr);
        if (!EFI_ERROR(st)) { mapAddr = addr; break; }
    }
    if (mapAddr == 0) {
        // Fallback: Allocate anywhere below 1GB (so it's identity mapped and fits in 32-bits)
        EFI_PHYSICAL_ADDRESS fallbackAddr = 0x3FFFFFFF;
        EFI_STATUS st = BS->AllocatePages(AllocateMaxAddress, EfiLoaderData, mapPages, &fallbackAddr);
        if (EFI_ERROR(st)) {
            Print(L"Failed to allocate memory map buffer below 1GB\r\n");
            while(1);
        }
        mapAddr = fallbackAddr;
    }
    mmap = (EFI_MEMORY_DESCRIPTOR *)(UINTN)mapAddr;

    // Exit Boot Services (no boot service calls allowed after this point)
    Print(L"Exiting boot services...\r\n");

    UINT32 *fb = (UINT32 *)(UINTN)(((UINT64)boot_info->fb_addr_hi << 32) | boot_info->fb_addr_lo);
    UINT32 fb_w = boot_info->fb_width;
    UINT32 pitch_px = (boot_info->fb_pitch > 0) ? (boot_info->fb_pitch / 4) : fb_w;

    // Milestone 1 (Magenta, y: 40-70): About to attempt ExitBootServices
    if (fb && fb_w > 0) {
        for (UINT32 y = 40; y < 70; y++) {
            for (UINT32 x = 0; x < fb_w; x++) {
                fb[y * pitch_px + x] = 0xFF00FF; // Magenta: Calling ExitBootServices
            }
        }
    }

    UINTN mapCapacity = mapPages * 0x1000;
    for (int retry = 0; retry < 10; retry++) {
        mapSize = mapCapacity;
        status = BS->GetMemoryMap(&mapSize, mmap, &mapKey, &descSize, &descVersion);
        if (EFI_ERROR(status)) {
            continue;
        }

        boot_info->memory_map_addr = (UINT32)(UINTN)mmap;
        boot_info->memory_map_entries = (UINT32)(mapSize / descSize);
        boot_info->memory_map_entry_size = (UINT32)descSize;

        status = BS->ExitBootServices(ImageHandle, mapKey);
        if (!EFI_ERROR(status)) {
            break;
        }
    }

    if (EFI_ERROR(status)) {
        // Milestone 2-FAIL (Red, y: 70-100): ExitBootServices failed
        if (fb && fb_w > 0) {
            for (UINT32 y = 70; y < 100; y++) {
                for (UINT32 x = 0; x < fb_w; x++) {
                    fb[y * pitch_px + x] = 0xFF0000; // Red: ExitBootServices FAILED
                }
            }
        }
        while(1);
    }

    SerialPrint(L"Boot services exited.\r\n");

    // Milestone 2-OK (Cyan, y: 70-100): ExitBootServices succeeded
    if (fb && fb_w > 0) {
        for (UINT32 y = 70; y < 100; y++) {
            for (UINT32 x = 0; x < fb_w; x++) {
                fb[y * pitch_px + x] = 0x00FFFF; // Cyan: ExitBootServices OK
            }
        }
    }

    // We are now in full control of the hardware. No EFI calls allowed.
    // Load GDT
    __asm__ volatile ("lgdt %0" : : "m"(gdtr));

    // Set segments
    __asm__ volatile (
        "mov $0x10, %ax \n"
        "mov %ax, %ds \n"
        "mov %ax, %es \n"
        "mov %ax, %fs \n"
        "mov %ax, %gs \n"
        "mov %ax, %ss \n"
    );

    // Milestone 3 (Yellow, y: 100-130): GDT and segments loaded
    if (fb && fb_w > 0) {
        for (UINT32 y = 100; y < 130; y++) {
            for (UINT32 x = 0; x < fb_w; x++) {
                fb[y * pitch_px + x] = 0xFFFF00; // Yellow: GDT loaded
            }
        }
    }

    // Milestone 4 (Orange, y: 130-160): Ready to jump to kernelAddr
    if (fb && fb_w > 0) {
        for (UINT32 y = 130; y < 160; y++) {
            for (UINT32 x = 0; x < fb_w; x++) {
                fb[y * pitch_px + x] = 0xFF8800; // Orange: Switching CR3 & Jumping
            }
        }
    }

    // Set CR3 and jump to the kernel. The kernel (pure_kernel.asm)
    // installs its own stack and GDT immediately, so after the CR3 switch we
    // must not touch the bootloader stack or any memory that isn't mapped.
    __asm__ volatile (
        "cli \n"
        "mov %1, %%cr3\n"
        "jmp *%0\n"
        : : "r"(kernelAddr), "r"(pml4) : "memory");

    while(1);
    return EFI_SUCCESS;
}
