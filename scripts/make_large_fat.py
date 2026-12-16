import struct
import os

def create_fat16_disk(filename, size_mb=200):
    size_bytes = size_mb * 1024 * 1024
    with open(filename, 'wb') as f:
        # 1. Write Boot Sector
        f.write(b'\xEB\x3C\x90')
        f.write(b'PUREOS  ')
        
        bytes_per_sector = 512
        sectors_per_cluster = 8  # 4096 byte clusters
        reserved_sectors = 1
        fat_count = 2
        root_entries = 512
        total_sectors = size_bytes // bytes_per_sector
        media_type = 0xF8
        
        # Calculate sectors per FAT
        clusters = total_sectors // sectors_per_cluster
        sectors_per_fat = (clusters * 2 + bytes_per_sector - 1) // bytes_per_sector
        
        f.write(struct.pack('<H', bytes_per_sector))
        f.write(struct.pack('<B', sectors_per_cluster))
        f.write(struct.pack('<H', reserved_sectors))
        f.write(struct.pack('<B', fat_count))
        f.write(struct.pack('<H', root_entries))
        f.write(struct.pack('<H', 0)) # total_sectors < 65535 is false for 200MB
        f.write(struct.pack('<B', media_type))
        f.write(struct.pack('<H', sectors_per_fat))
        f.write(struct.pack('<H', 63))
        f.write(struct.pack('<H', 16))
        f.write(struct.pack('<I', 0))
        f.write(struct.pack('<I', total_sectors))
        
        # Extended BPB
        f.write(b'\x80') # Drive number
        f.write(b'\x00') # Reserved
        f.write(b'\x29') # Boot sig
        f.write(b'\x01\x02\x03\x04') # Vol ID
        f.write(b'PURE STORAGE') # Vol Label
        f.write(b'FAT16   ') # FS Type
        
        # Padding for boot sector
        f.seek(510)
        f.write(b'\x55\xAA')
        
        # 2. Initialize FATs
        for i in range(fat_count):
            f.seek((reserved_sectors + i * sectors_per_fat) * bytes_per_sector)
            f.write(struct.pack('<H', 0xFFF8))
            f.write(struct.pack('<H', 0xFFFF))
            # fill the rest of the fat sector with 0
            f.seek((reserved_sectors + (i + 1) * sectors_per_fat) * bytes_per_sector - 1)
            f.write(b'\x00')
        
        # 3. Initialize Root Directory
        root_dir_start = reserved_sectors + fat_count * sectors_per_fat
        f.seek(root_dir_start * bytes_per_sector)
        f.write(b'\x00' * (root_entries * 32))
        
        # 4. Fill rest of disk with 0
        f.seek(size_bytes - 1)
        f.write(b'\x00')

    print(f"Created {filename} ({size_mb}MB FAT16)")

if __name__ == "__main__":
    create_fat16_disk("pure_data.img", 200)
