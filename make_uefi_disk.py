import struct
import os

# Layout (true dual-boot MBR disk):
#   LBA 0          : boot_sect.bin (512B MBR boot code + 55AA)
#   LBA 1-3        : stage2.bin (1536B); LBA 3 tail holds kernel sector count
#   LBA 4 ...      : kernel.bin (flat binary, loaded at 0x100000)
#   LBA 24576      : ESP partition (0xEF, 32MB FAT16) -> EFI/BOOT/BOOTX64.EFI
#   LBA 102400     : data partition (0x0C, from pure_data.img)
ESP_LBA = 24576          # 12MB; must be after kernel (ends ~LBA 17128)
ESP_SECTORS = 65536      # 32MB
DATA_LBA = 102400        # 50MB
DATA_SECTORS = 512000    # 250MB (fills the 300MB disk)

def create_uefi_disk():
    total_size = 300 * 1024 * 1024
    disk = bytearray(total_size)

    # 1. MBR boot code (BIOS path)
    if os.path.exists('build/boot_sect.bin'):
        with open('build/boot_sect.bin', 'rb') as f:
            boot_code = f.read()
            disk[0:len(boot_code)] = boot_code

    disk[510:512] = b'\x55\xAA'

    # MBR partition table: [boot_ind, start_chs, sys_id, end_chs, start_lba, sectors]
    # Partition 1: ESP (0xEF)
    p1 = struct.pack('<B3sB3sII', 0x80, b'\x00\x00\x00', 0xEF, b'\xFF\xFF\xFF', ESP_LBA, ESP_SECTORS)
    disk[446:446+16] = p1
    # Partition 2: Data (0x0C FAT32)
    p2 = struct.pack('<B3sB3sII', 0x00, b'\x00\x00\x00', 0x0C, b'\xFF\xFF\xFF', DATA_LBA, DATA_SECTORS)
    disk[462:462+16] = p2

    # 2. Stage2 (LBA 1-3) and kernel (LBA 4+)
    if os.path.exists('build/stage2.bin'):
        with open('build/stage2.bin', 'rb') as f:
            stage2 = f.read()
            disk[512:512+len(stage2)] = stage2

    if os.path.exists('build/kernel.bin'):
        with open('build/kernel.bin', 'rb') as f:
            kernel_bin = f.read()
        # Kernel sector count injected at end of sector 3 (LBA 3)
        kernel_sectors = (len(kernel_bin) + 511) // 512
        disk[2044:2048] = kernel_sectors.to_bytes(4, byteorder='little')
        disk[2048:2048+len(kernel_bin)] = kernel_bin

    # 3. Build the ESP (FAT16) as a separate buffer then place it at ESP_LBA
    esp_offset = ESP_LBA * 512
    esp_size = ESP_SECTORS * 512
    esp = bytearray(esp_size)

    esp[0:3] = b'\xEB\x3C\x90'
    esp[3:11] = b'MSDOS5.0'
    bps = 512
    spc = 8            # 4096 byte clusters
    res = 1
    fats = 2
    root_entries = 512
    total_sectors = ESP_SECTORS
    media = 0xF8
    spf = 32           # clusters=8192 -> spf = 8192*2/512 = 32

    esp[11:13] = struct.pack('<H', bps)
    esp[13:14] = struct.pack('<B', spc)
    esp[14:16] = struct.pack('<H', res)
    esp[16:17] = struct.pack('<B', fats)
    esp[17:19] = struct.pack('<H', root_entries)
    esp[19:21] = struct.pack('<H', 0)
    esp[21:22] = struct.pack('<B', media)
    esp[22:24] = struct.pack('<H', spf)
    esp[24:26] = struct.pack('<H', 63)
    esp[26:28] = struct.pack('<H', 16)
    esp[28:32] = struct.pack('<I', 0)
    esp[32:36] = struct.pack('<I', total_sectors)
    esp[36:37] = b'\x80'
    esp[38:39] = b'\x29'
    esp[39:43] = b'\x01\x02\x03\x04'
    esp[43:54] = b'ESP STORAGE'
    esp[54:62] = b'FAT16   '
    esp[510:512] = b'\x55\xAA'

    # FAT tables
    for i in range(fats):
        f_off = (res + i * spf) * bps
        esp[f_off:f_off+4] = b'\xF8\xFF\xFF\xFF'

    root_off = (res + fats * spf) * bps
    data_off = root_off + (root_entries * 32)

    # Root: EFI (dir, cluster 2), KERNEL.BIN (file, cluster 4+)
    # EFI dir: BOOT (dir, cluster 3); BOOT dir: BOOTX64.EFI
    esp[root_off:root_off+11] = b'EFI        '
    esp[root_off+11] = 0x10
    esp[root_off+26:root_off+28] = struct.pack('<H', 2)

    efi_dir = data_off + (2 - 2) * spc * bps
    esp[efi_dir:efi_dir+11] = b'BOOT       '
    esp[efi_dir+11] = 0x10
    esp[efi_dir+26:efi_dir+28] = struct.pack('<H', 3)

    # Mark clusters 2 and 3 as EOF
    for i in range(fats):
        fo = (res + i * spf) * bps
        esp[fo+2*2:fo+2*2+2] = b'\xFF\xFF'
        esp[fo+3*2:fo+3*2+2] = b'\xFF\xFF'

    current_cluster = 4

    def write_file(filename, fat_name, dir_offset, dir_idx):
        nonlocal current_cluster
        if not os.path.exists(filename):
            print(f"Skipping {filename}")
            return
        with open(filename, 'rb') as f:
            data = f.read()
        size = len(data)
        req_clusters = (size + (spc * bps) - 1) // (spc * bps)
        start_cluster = current_cluster

        entry = dir_offset + dir_idx * 32
        esp[entry:entry+11] = fat_name
        esp[entry+11] = 0x20
        esp[entry+26:entry+28] = struct.pack('<H', start_cluster)
        esp[entry+28:entry+32] = struct.pack('<I', size)

        for c in range(req_clusters):
            fat_val = current_cluster + 1 if c < req_clusters - 1 else 0xFFFF
            for i in range(fats):
                fo = (res + i * spf) * bps + current_cluster * 2
                esp[fo:fo+2] = struct.pack('<H', fat_val)
            d_off = data_off + (current_cluster - 2) * spc * bps
            chunk = data[c * spc * bps : (c+1) * spc * bps]
            esp[d_off:d_off+len(chunk)] = chunk
            current_cluster += 1

    write_file('build/kernel.bin', b'KERNEL  BIN', root_off, 1)

    boot_dir = data_off + (3 - 2) * spc * bps
    write_file('build/BOOTX64.EFI', b'BOOTX64 EFI', boot_dir, 0)

    # Copy ESP onto main disk
    disk[esp_offset:esp_offset+esp_size] = esp

    # 4. Data partition
    # Prefer pureos.img (bulk_upload_icons.py uploads all files into it at the
    # 50MB data partition); fall back to the standalone pure_data.img.
    data_offset = DATA_LBA * 512
    data_source = None
    if os.path.exists('pureos.img'):
        data_source = 'pureos.img'
    elif os.path.exists('pure_data.img'):
        data_source = 'pure_data.img'

    if data_source:
        with open(data_source, 'rb') as f:
            f.seek(50 * 1024 * 1024)
            data_disk = f.read()
            if len(data_disk) > (total_size - data_offset):
                data_disk = data_disk[:(total_size - data_offset)]
            disk[data_offset:data_offset+len(data_disk)] = data_disk
            print(f"Merged {data_source} data partition at LBA {DATA_LBA}")

    with open('pureos_uefi.img', 'wb') as f:
        f.write(disk)

    print("Created pureos_uefi.img (Dual-Boot MBR/UEFI)")

if __name__ == '__main__':
    create_uefi_disk()
