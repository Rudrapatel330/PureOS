import os
import struct
import sys

def to_fat_name(filename):
    fat_name = [' '] * 11
    if filename in ('.', '..'):
        fat_name[0] = '.'
        if filename == '..': fat_name[1] = '.'
        return ''.join(fat_name).encode('ascii')
    p = 0
    i = 0
    while i < 8 and p < len(filename) and filename[p] != '.':
        c = filename[p].upper()
        fat_name[i] = c
        i += 1
        p += 1
    while p < len(filename) and filename[p] != '.':
        p += 1
    if p < len(filename) and filename[p] == '.':
        p += 1
        i = 0
        while i < 3 and p < len(filename):
            c = filename[p].upper()
            fat_name[8 + i] = c
            i += 1
            p += 1
    return ''.join(fat_name).encode('ascii')

class Fat16FS:
    def __init__(self, disk_path, offset):
        self.disk_path = disk_path
        self.offset = offset
        self.f = open(disk_path, 'r+b')
        self._read_bpb()
        self._read_fat()

    def close(self):
        if self.f:
            self.f.close()
            self.f = None

    def _read_bpb(self):
        f = self.f
        f.seek(self.offset + 11)
        self.bytes_per_sector = struct.unpack('<H', f.read(2))[0]
        self.sectors_per_cluster = struct.unpack('<B', f.read(1))[0]
        self.reserved_sectors = struct.unpack('<H', f.read(2))[0]
        f.seek(self.offset + 16)
        self.fat_count = struct.unpack('<B', f.read(1))[0]
        f.seek(self.offset + 17)
        self.root_entries = struct.unpack('<H', f.read(2))[0]
        f.seek(self.offset + 22)
        self.sectors_per_fat = struct.unpack('<H', f.read(2))[0]

        self.cluster_size = self.bytes_per_sector * self.sectors_per_cluster
        self.fat_start = self.offset + (self.reserved_sectors * self.bytes_per_sector)
        self.root_start = self.fat_start + (self.fat_count * self.sectors_per_fat * self.bytes_per_sector)
        self.data_start = self.root_start + (self.root_entries * 32)

    def _read_fat(self):
        self.f.seek(self.fat_start)
        fat_raw = self.f.read(self.sectors_per_fat * self.bytes_per_sector)
        num_entries = len(fat_raw) // 2
        self.fat = list(struct.unpack(f'<{num_entries}H', fat_raw))

    def _write_fat(self):
        new_fat_bin = struct.pack(f'<{len(self.fat)}H', *self.fat)
        for i in range(self.fat_count):
            self.f.seek(self.fat_start + i * self.sectors_per_fat * self.bytes_per_sector)
            self.f.write(new_fat_bin)

    def _alloc_clusters(self, count):
        clusters = []
        for i in range(2, len(self.fat)):
            if self.fat[i] == 0x0000:
                clusters.append(i)
                if len(clusters) == count:
                    break
        if len(clusters) < count:
            raise RuntimeError(f"Disk full: needed {count} clusters, found {len(clusters)}")
        for idx, c in enumerate(clusters):
            self.fat[c] = 0xFFFF if idx == len(clusters) - 1 else clusters[idx + 1]
        return clusters

    def _free_cluster_chain(self, start_cluster):
        curr = start_cluster
        num_entries = len(self.fat)
        while 2 <= curr < num_entries and curr < 0xFFF8:
            nxt = self.fat[curr]
            self.fat[curr] = 0x0000
            curr = nxt

    def ensure_directory(self, dir_name_11):
        if isinstance(dir_name_11, str):
            dir_name_11 = dir_name_11.encode('ascii')
        dir_name_11 = dir_name_11[:11].ljust(11)

        # 1. Scan root directory
        self.f.seek(self.root_start)
        root_data = bytearray(self.f.read(self.root_entries * 32))
        free_slot = -1
        for i in range(self.root_entries):
            entry = root_data[i*32 : (i+1)*32]
            if entry[0] in (0x00, 0xE5):
                if free_slot == -1:
                    free_slot = i
                if entry[0] == 0x00:
                    break
            elif entry[0:11] == dir_name_11:
                cluster = struct.unpack('<H', entry[26:28])[0]
                return cluster

        if free_slot == -1:
            raise RuntimeError("No free root directory entries for new dir")

        # 2. Allocate 1 cluster for directory
        cluster = self._alloc_clusters(1)[0]
        self._write_fat()

        # 3. Initialize directory cluster with . and .. entries
        cluster_offset = self.data_start + (cluster - 2) * self.cluster_size
        dir_data = bytearray(self.cluster_size)

        # . entry
        dir_data[0:11] = b'.          '
        dir_data[11] = 0x10
        struct.pack_into('<H', dir_data, 26, cluster)

        # .. entry (parent = root = 0)
        dir_data[32:43] = b'..         '
        dir_data[43] = 0x10
        struct.pack_into('<H', dir_data, 26, 0)

        self.f.seek(cluster_offset)
        self.f.write(dir_data)

        # 4. Write root directory entry
        entry = bytearray(32)
        entry[0:11] = dir_name_11
        entry[11] = 0x10  # Directory
        struct.pack_into('<H', entry, 26, cluster)
        struct.pack_into('<I', entry, 28, 0)

        entry_offset = self.root_start + free_slot * 32
        self.f.seek(entry_offset)
        self.f.write(entry)
        print(f"Created directory {dir_name_11.decode('ascii').strip()} at cluster {cluster}")
        return cluster

    def upload_file(self, dir_cluster, fat_name_11, file_data):
        if isinstance(fat_name_11, str):
            fat_name_11 = fat_name_11.encode('ascii')
        fat_name_11 = fat_name_11[:11].ljust(11)
        file_size = len(file_data)
        needed_clusters = (file_size + self.cluster_size - 1) // self.cluster_size
        if needed_clusters == 0:
            needed_clusters = 1

        # Scan directory entries for slot / overwrite
        entry_file_offset = -1

        if dir_cluster == 0: # Root directory
            self.f.seek(self.root_start)
            data = bytearray(self.f.read(self.root_entries * 32))
            for i in range(self.root_entries):
                entry = data[i*32 : (i+1)*32]
                if entry[0] in (0x00, 0xE5):
                    if entry_file_offset == -1:
                        entry_file_offset = self.root_start + i * 32
                    if entry[0] == 0x00:
                        break
                elif entry[0:11] == fat_name_11:
                    entry_file_offset = self.root_start + i * 32
                    old_cluster = struct.unpack('<H', entry[26:28])[0]
                    self._free_cluster_chain(old_cluster)
                    break
        else: # Subdirectory cluster chain
            curr = dir_cluster
            while 2 <= curr < len(self.fat) and curr < 0xFFF8:
                cluster_off = self.data_start + (curr - 2) * self.cluster_size
                self.f.seek(cluster_off)
                data = bytearray(self.f.read(self.cluster_size))
                entries_per_cluster = self.cluster_size // 32
                for i in range(entries_per_cluster):
                    entry = data[i*32 : (i+1)*32]
                    if entry[0] in (0x00, 0xE5):
                        if entry_file_offset == -1:
                            entry_file_offset = cluster_off + i * 32
                        if entry[0] == 0x00:
                            break
                    elif entry[0:11] == fat_name_11:
                        entry_file_offset = cluster_off + i * 32
                        old_cluster = struct.unpack('<H', entry[26:28])[0]
                        self._free_cluster_chain(old_cluster)
                        break
                if entry_file_offset != -1:
                    break
                curr = self.fat[curr]

        if entry_file_offset == -1:
            raise RuntimeError(f"No directory slot available for {fat_name_11}")

        # Allocate clusters
        clusters = self._alloc_clusters(needed_clusters)

        # Write data
        for i, c in enumerate(clusters):
            chunk = file_data[i * self.cluster_size : (i + 1) * self.cluster_size]
            if len(chunk) < self.cluster_size:
                chunk = chunk + b'\x00' * (self.cluster_size - len(chunk))
            self.f.seek(self.data_start + (c - 2) * self.cluster_size)
            self.f.write(chunk)

        # Update FAT
        self._write_fat()

        # Write directory entry
        entry_struct = struct.pack('<11sBBBHHHHHHHI',
            fat_name_11, 0x20, 0, 0, 0, 0, 0, 0, 0, 0,
            clusters[0], file_size
        )
        self.f.seek(entry_file_offset)
        self.f.write(entry_struct)
        print(f"  Uploaded {fat_name_11.decode('latin-1')} ({file_size} bytes, {needed_clusters} clusters)")
