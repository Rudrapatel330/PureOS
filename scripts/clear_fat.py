import os
import struct

def clear_fat():
    disk_path = 'pure_data.img'
    if not os.path.exists(disk_path):
        print("pure_data.img not found")
        return

    with open(disk_path, 'r+b') as f:
        # Read BPB
        f.seek(11)
        bytes_per_sector = struct.unpack('<H', f.read(2))[0]
        sectors_per_cluster = struct.unpack('<B', f.read(1))[0]
        reserved_sectors = struct.unpack('<H', f.read(2))[0]
        
        f.seek(16)
        fat_count = struct.unpack('<B', f.read(1))[0]
        
        f.seek(17)
        root_entries = struct.unpack('<H', f.read(2))[0]
        
        f.seek(22)
        sectors_per_fat = struct.unpack('<H', f.read(2))[0]

        fat_start = reserved_sectors * bytes_per_sector
        root_start = fat_start + (fat_count * sectors_per_fat * bytes_per_sector)
        
        # 1. Clear FATs
        for i in range(fat_count):
            f.seek(fat_start + i * sectors_per_fat * bytes_per_sector)
            # The first two entries are reserved. Usually F8 FF FF FF for FAT16.
            # We'll just write F8 FF FF FF and then zeros.
            f.write(b'\xF8\xFF\xFF\xFF')
            zeros_size = (sectors_per_fat * bytes_per_sector) - 4
            f.write(b'\x00' * zeros_size)

        # 2. Clear Root Directory
        f.seek(root_start)
        f.write(b'\x00' * (root_entries * 32))

        print("Successfully wiped pure_data.img")

if __name__ == '__main__':
    clear_fat()
