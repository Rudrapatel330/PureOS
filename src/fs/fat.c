#include "fat.h"
#include "../drivers/disk.h"
#include "../kernel/heap.h"
#include "../kernel/string.h"
#include "../boot/boot_info.h"
#include "vfs.h"
#include "vfs_cache.h"
#include "partition.h"

static fat_bpb_t bpb;
static uint32_t first_data_sector;
static uint32_t root_dir_sectors;
static uint32_t first_root_dir_sector;
static int use_secondary_ata = 0; // 1 = data disk found on ATA2
static int use_ram_data = 0;      // 1 = mount the RAM-resident data partition
static uint8_t *ram_data_base = 0;
static uint32_t ram_data_size = 0;
uint32_t fat_partition_offset = 0;
static int is_fat32 = 0;
static uint32_t sectors_per_fat;

extern void print_serial(const char *);

static uint32_t get_entry_cluster(fat_dir_entry_t *entry) {
  return (uint32_t)entry->first_cluster_low |
         ((uint32_t)entry->first_cluster_high << 16);
}

static void set_entry_cluster(fat_dir_entry_t *entry, uint32_t cluster) {
  entry->first_cluster_low = (uint16_t)(cluster & 0xFFFF);
  entry->first_cluster_high = (uint16_t)((cluster >> 16) & 0xFFFF);
}

// === Block Cache for Disk Reads ===
#define BLOCK_CACHE_SIZE 128

typedef struct {
  uint32_t lba;
  uint8_t data[512];
  int valid;
  uint32_t last_used; // Simple LRU counter
} cache_entry_t;

static cache_entry_t block_cache[BLOCK_CACHE_SIZE];
static uint32_t cache_access_counter = 0;

// Wrapper: Read from whichever disk FAT is mounted on (with caching)
static int fat_disk_read(uint32_t lba, uint8_t *buffer) {
  // Check cache first
  for (int i = 0; i < BLOCK_CACHE_SIZE; i++) {
    if (block_cache[i].valid && block_cache[i].lba == lba) {
      // Cache hit
      block_cache[i].last_used = ++cache_access_counter;
      memcpy(buffer, block_cache[i].data, 512);
      return 1;
    }
  }

  // Cache miss — read from disk (or the RAM-resident data partition)
  int result = 0;
  if (use_ram_data) {
    if ((uint64_t)lba * 512 + 512 <= ram_data_size) {
      memcpy(buffer, ram_data_base + (uint64_t)lba * 512, 512);
      result = 1;
    } else {
      result = 0;
    }
  } else if (use_secondary_ata)
    result = ata2_read_sector(lba, buffer);
  else
    result = disk_read_sector(lba + fat_partition_offset, buffer);

  if (result == 1) {
    // Find an empty slot or the LRU slot
    int slot = 0;
    uint32_t oldest = 0xFFFFFFFF;
    for (int i = 0; i < BLOCK_CACHE_SIZE; i++) {
      if (!block_cache[i].valid) {
        slot = i;
        break;
      }
      if (block_cache[i].last_used < oldest) {
        oldest = block_cache[i].last_used;
        slot = i;
      }
    }
    block_cache[slot].lba = lba;
    memcpy(block_cache[slot].data, buffer, 512);
    block_cache[slot].valid = 1;
    block_cache[slot].last_used = ++cache_access_counter;
  }
  return result;
}

// Wrapper: Write to whichever disk FAT is mounted on
static int fat_disk_write(uint32_t lba, uint8_t *buffer) {
  // Invalidate cache for this sector on write
  for (int i = 0; i < BLOCK_CACHE_SIZE; i++) {
    if (block_cache[i].valid && block_cache[i].lba == lba) {
      block_cache[i].valid = 0;
      break;
    }
  }
  if (use_ram_data) {
    // Writes go to the RAM copy only — the physical disk is never touched.
    // This guarantees boot-from-USB never writes to the laptop's internal SSD.
    if ((uint64_t)lba * 512 + 512 <= ram_data_size) {
      memcpy(ram_data_base + (uint64_t)lba * 512, buffer, 512);
      return 1;
    }
    return 0;
  }

  print_serial("FAT: Physical disk write BLOCKED (Read-only disk protection active)\n");
  return 0;
}

// Forward-declared; defined after fat_get_next_cluster().
static int fat_has_pureos_marker(void);

int fat_init() {
  print_serial("FAT: Initializing driver...\n");
  uint8_t boot_sector[512];

  // Preferred source: the RAM-resident data partition provided by the UEFI
  // bootloader. On real hardware booting from USB the kernel cannot read the
  // USB stick (no USB storage driver), so the bootloader copies the data
  // partition into low RAM and we mount it from there — never touching the
  // laptop's internal disk.
  boot_info_t *binfo = (boot_info_t *)BOOT_INFO_ADDR;
  if (binfo->magic == BOOT_INFO_MAGIC &&
      binfo->boot_method == BOOT_METHOD_UEFI &&
      binfo->data_present &&
      binfo->data_size > 0) {
    uint64_t dbase =
        ((uint64_t)binfo->data_addr_hi << 32) | binfo->data_addr_lo;
    if (dbase != 0 && dbase < 0x40000000ULL) {
      print_serial("FAT: Mounting RAM-resident data partition.\n");
      use_ram_data = 1;
      ram_data_base = (uint8_t *)(uintptr_t)dbase;
      ram_data_size = binfo->data_size;
      memcpy(boot_sector, ram_data_base, 512);
      fat_partition_offset = 0;
    }
  }

  // Try secondary ATA first (persistent data disk)
  if (!use_ram_data && ata2_detect()) {
    print_serial("FAT: Data disk detected on ATA2!\n");
    use_secondary_ata = 1;
    if (!ata2_read_sector(0, boot_sector)) {
      print_serial("FAT: ATA2 Read Error, falling back...\n");
      use_secondary_ata = 0;
    }
  }

  // Fallback to primary ATA
  if (!use_ram_data && !use_secondary_ata) {
    if (!disk_read_sector(0, boot_sector)) {
      print_serial("FAT: Disk Read Error\n");
      return 0;
    }

    // Check if sector 0 looks like a BPB.
    // Standard FAT boot sectors have 0x55AA at 510.
    // BUT we must also check bps=512 and fat_count=1 or 2 to avoid bootloader
    // code.
    int looks_like_vbr = (boot_sector[510] == 0x55 && boot_sector[511] == 0xAA);
    if (looks_like_vbr) {
      uint16_t bps = *(uint16_t *)&boot_sector[11];
      uint8_t count = boot_sector[16];
      if (bps != 512 || (count != 1 && count != 2)) {
        looks_like_vbr = 0;
      }
    }

    if (!looks_like_vbr) {
      print_serial("FAT: No valid BPB at Sector 0 (likely MBR/Bootloader), "
                   "searching for partition...\n");
                   
      uint32_t part_lba = partition_find_fat();
      if (part_lba == 0) {
        // Fallback: PureOS data partition is at LBA 102400 (50MB)
        print_serial("FAT: No partition table entry found, trying fallback LBA 102400...\n");
        part_lba = 102400;
      }
      if (part_lba != 0) {
        if (disk_read_sector(part_lba, boot_sector)) {
          if (boot_sector[510] == 0x55 && boot_sector[511] == 0xAA) {
            uint16_t bps = *(uint16_t *)&boot_sector[11];
            if (bps == 512) {
              print_serial("FAT: Partition found at LBA!\n");
              fat_partition_offset = part_lba;
            }
          }
        }
      }
      if (fat_partition_offset == 0) {
        print_serial("FAT: No valid FAT partition found on disk.\n");
        return 0;
      }
    }
  }

  for (int i = 0; i < sizeof(fat_bpb_t); i++)
    ((uint8_t *)&bpb)[i] = boot_sector[i];

  print_serial("FAT: BPB - bps=");
  char b1[12];
  k_itoa(bpb.bytes_per_sector, b1);
  print_serial(b1);
  print_serial(" spc=");
  k_itoa(bpb.sectors_per_cluster, b1);
  print_serial(b1);
  print_serial(" res=");
  k_itoa(bpb.reserved_sectors, b1);
  print_serial(b1);
  print_serial(" fat_cnt=");
  k_itoa(bpb.fat_count, b1);
  print_serial(b1);
  print_serial(" root_ent=");
  k_itoa(bpb.root_entries, b1);
  print_serial(b1);
  print_serial("\n");

  if (bpb.bytes_per_sector == 0 || bpb.sectors_per_cluster == 0) {
    print_serial("FAT: No valid BPB found.\n");
    return 0;
  }

  sectors_per_fat = (bpb.sectors_per_fat != 0)
                        ? bpb.sectors_per_fat
                        : bpb.ext.fat32.sectors_per_fat32;

  print_serial("FAT: sectors_per_fat=");
  k_itoa(sectors_per_fat, b1);
  print_serial(b1);
  print_serial("\n");

  root_dir_sectors = ((bpb.root_entries * 32) + (bpb.bytes_per_sector - 1)) /
                     bpb.bytes_per_sector;

  first_root_dir_sector =
      bpb.reserved_sectors + (bpb.fat_count * sectors_per_fat);
  first_data_sector = first_root_dir_sector + root_dir_sectors;

  uint32_t total_sectors = (bpb.total_sectors_short != 0)
                               ? bpb.total_sectors_short
                               : bpb.total_sectors_long;
  uint32_t data_sectors = total_sectors - first_data_sector;
  uint32_t total_clusters = data_sectors / bpb.sectors_per_cluster;

  if (total_clusters >= 65525) {
    is_fat32 = 1;
    print_serial("FAT: Detected FAT32\n");
  } else {
    is_fat32 = 0;
    print_serial("FAT: Detected FAT12/16\n");
  }

  uint32_t root_cluster =
      is_fat32 ? bpb.ext.fat32.root_cluster : FAT_ROOT_CLUSTER;

  if (use_secondary_ata)
    print_serial("FAT: Persistent data disk ready (C:)\n");
  else
    print_serial("FAT: Ready (boot disk)\n");

  // Only mount if it is genuinely a PureOS data partition. The RAM image is
  // trusted (the bootloader verified its MBR), but a disk-scanned volume could
  // be an unrelated FAT partition on the laptop's internal drive.
  if (!use_ram_data && !fat_has_pureos_marker()) {
    print_serial("FAT: No PURE_DATA marker on this volume, refusing to mount "
                 "(protects internal disk).\n");
    return 0;
  }

  // Mount FAT at /
  vfs_inode_t *fat_inode = (vfs_inode_t *)kmalloc(sizeof(vfs_inode_t));
  memset(fat_inode, 0, sizeof(vfs_inode_t));
  fat_inode->mode = VFS_DIRECTORY | 0777;
  fat_inode->inode_no = root_cluster;
  extern file_operations_t fat_file_ops;
  extern inode_operations_t fat_inode_ops;
  fat_inode->i_ops = &fat_inode_ops;
  fat_inode->f_ops = &fat_file_ops;

  vfs_dentry_t *fat_root = (vfs_dentry_t *)kmalloc(sizeof(vfs_dentry_t));
  memset(fat_root, 0, sizeof(vfs_dentry_t));
  strcpy(fat_root->name, "/");
  fat_root->flags = VFS_DIRECTORY;
  fat_root->inode = fat_inode;
  vfs_root = fat_root; // Set FAT as global root
  vfs_mount("/", fat_root);

  return 1;
}

uint32_t fat_get_root_cluster() {
  return is_fat32 ? bpb.ext.fat32.root_cluster : FAT_ROOT_CLUSTER;
}

static void to_fat_name(const char *filename, char *fat_name) {
  for (int i = 0; i < 11; i++)
    fat_name[i] = ' ';

  // Special case for . and ..
  if (strcmp(filename, ".") == 0) {
    fat_name[0] = '.';
    return;
  }
  if (strcmp(filename, "..") == 0) {
    fat_name[0] = '.';
    fat_name[1] = '.';
    return;
  }

  int p = 0;
  for (int i = 0; i < 8 && filename[p] && filename[p] != '.'; i++) {
    char c = filename[p++];
    if (c >= 'a' && c <= 'z')
      c -= 32;
    fat_name[i] = c;
  }
  while (filename[p] && filename[p] != '.')
    p++;
  if (filename[p] == '.') {
    p++;
    for (int i = 0; i < 3 && filename[p]; i++) {
      char c = filename[p++];
      if (c >= 'a' && c <= 'z')
        c -= 32;
      fat_name[i + 8] = c;
    }
  }
}

static uint32_t fat_get_next_cluster(uint32_t cluster) {
  uint32_t fat_offset;
  if (is_fat32) {
    fat_offset = cluster * 4;
  } else {
    fat_offset = cluster * 2;
  }

  uint8_t buffer[512];
  uint32_t fat_sector = bpb.reserved_sectors + (fat_offset / 512);
  if (!fat_disk_read(fat_sector, buffer))
    return is_fat32 ? 0x0FFFFFFF : 0xFFFF;

  if (is_fat32) {
    return (*(uint32_t *)&buffer[fat_offset % 512]) & 0x0FFFFFFF;
  } else {
    return *(uint16_t *)&buffer[fat_offset % 512];
  }
}

static void fat_set_next_cluster(uint32_t cluster, uint32_t next) {
  uint32_t fat_offset;
  if (is_fat32) {
    fat_offset = cluster * 4;
  } else {
    fat_offset = cluster * 2;
  }

  uint8_t buffer[512];
  uint32_t fat_sector = bpb.reserved_sectors + (fat_offset / 512);

  if (!fat_disk_read(fat_sector, buffer))
    return;

  if (is_fat32) {
    *(uint32_t *)&buffer[fat_offset % 512] = next;
  } else {
    *(uint16_t *)&buffer[fat_offset % 512] = (uint16_t)next;
  }

  fat_disk_write(fat_sector, buffer);
}

static uint32_t fat_allocate_cluster() {
  uint8_t buffer[512];
  for (uint32_t sector = 0; sector < sectors_per_fat; sector++) {
    if (!fat_disk_read(bpb.reserved_sectors + sector, buffer))
      break;

    if (is_fat32) {
      uint32_t *fat = (uint32_t *)buffer;
      for (int i = 0; i < 128; i++) {
        uint32_t cluster = sector * 128 + i;
        if (cluster < 2)
          continue;
        if ((fat[i] & 0x0FFFFFFF) == 0) {
          fat[i] = 0x0FFFFFFF;
          fat_disk_write(bpb.reserved_sectors + sector, buffer);
          return cluster;
        }
      }
    } else {
      uint16_t *fat = (uint16_t *)buffer;
      for (int i = 0; i < 256; i++) {
        uint32_t cluster = sector * 256 + i;
        if (cluster < 2)
          continue;
        if (fat[i] == 0) {
          fat[i] = 0xFFFF;
          fat_disk_write(bpb.reserved_sectors + sector, buffer);
          return cluster;
        }
      }
    }
  }
  return 0;
}

// Safety check: verify a disk-scanned FAT volume is really a PureOS data
// partition (PURE_DATA volume label or SYSTEM directory) before mounting it.
// Prevents the OS from mounting/writing an arbitrary FAT partition found on a
// laptop's internal drive when booting from media it can't otherwise read.
static int fat_has_pureos_marker(void) {
  uint8_t buffer[512];
  uint32_t root_cluster =
      is_fat32 ? bpb.ext.fat32.root_cluster : FAT_ROOT_CLUSTER;

  if (!is_fat32) {
    for (uint32_t sector = 0; sector < root_dir_sectors; sector++) {
      if (!fat_disk_read(first_root_dir_sector + sector, buffer))
        break;
      fat_dir_entry_t *entries = (fat_dir_entry_t *)buffer;
      for (int i = 0; i < 512 / sizeof(fat_dir_entry_t); i++) {
        uint8_t c = (uint8_t)entries[i].filename[0];
        if (c == 0x00 || c == 0xE5)
          continue;
        if (entries[i].attributes == FAT_ATTR_VOLUME_ID &&
            memcmp(entries[i].filename, "PURE_DATA  ", 11) == 0)
          return 1;
        if (entries[i].attributes == FAT_ATTR_DIRECTORY &&
            memcmp(entries[i].filename, "SYSTEM     ", 11) == 0)
          return 1;
      }
    }
  } else {
    uint32_t cluster = root_cluster;
    uint32_t eof = 0x0FFFFFF8;
    while (cluster >= 2 && cluster < eof) {
      uint32_t sector =
          first_data_sector + (cluster - 2) * bpb.sectors_per_cluster;
      for (int s = 0; s < bpb.sectors_per_cluster; s++) {
        if (!fat_disk_read(sector + s, buffer))
          return 0;
        fat_dir_entry_t *entries = (fat_dir_entry_t *)buffer;
        for (int i = 0; i < 512 / sizeof(fat_dir_entry_t); i++) {
          uint8_t c = (uint8_t)entries[i].filename[0];
          if (c == 0x00 || c == 0xE5)
            continue;
          if (entries[i].attributes == FAT_ATTR_VOLUME_ID &&
              memcmp(entries[i].filename, "PURE_DATA  ", 11) == 0)
            return 1;
          if (entries[i].attributes == FAT_ATTR_DIRECTORY &&
              memcmp(entries[i].filename, "SYSTEM     ", 11) == 0)
            return 1;
        }
      }
      cluster = fat_get_next_cluster(cluster);
    }
  }
  return 0;
}

static int raw_find_in_dir(uint32_t dir_cluster, const char *name,
                           fat_dir_entry_t *out_entry) {
  uint8_t buffer[512];
  char fat_name[11];
  to_fat_name(name, fat_name);

  if (!is_fat32 && dir_cluster == FAT_ROOT_CLUSTER) {
    for (int sector = 0; sector < root_dir_sectors; sector++) {
      if (!fat_disk_read(first_root_dir_sector + sector, buffer))
        break;
      fat_dir_entry_t *entries = (fat_dir_entry_t *)buffer;
      for (int i = 0; i < 512 / sizeof(fat_dir_entry_t); i++) {
        if ((uint8_t)entries[i].filename[0] == 0x00)
          continue;
        if ((uint8_t)entries[i].filename[0] == 0xE5)
          continue;
        if (memcmp(entries[i].filename, fat_name, 11) == 0) {
          if (out_entry)
            *out_entry = entries[i];
          return 1;
        }
      }
    }
  } else {
    // For FAT32, the root is handled like any other cluster chain
    uint32_t cluster = dir_cluster;
    uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;

    while (cluster >= 2 && cluster < eof) {
      uint32_t sector =
          first_data_sector + (cluster - 2) * bpb.sectors_per_cluster;
      for (int s = 0; s < bpb.sectors_per_cluster; s++) {
        if (!fat_disk_read(sector + s, buffer))
          return 0;
        fat_dir_entry_t *entries = (fat_dir_entry_t *)buffer;
        for (int i = 0; i < 512 / sizeof(fat_dir_entry_t); i++) {
          if ((uint8_t)entries[i].filename[0] == 0x00)
            continue;
          if ((uint8_t)entries[i].filename[0] == 0xE5)
            continue;
          if (memcmp(entries[i].filename, fat_name, 11) == 0) {
            if (out_entry)
              *out_entry = entries[i];
            return 1;
          }
        }
      }
      cluster = fat_get_next_cluster(cluster);
    }
  }
  return 0;
}

uint32_t fat_resolve_path(const char *path, uint32_t start_cluster) {
  uint32_t root_cluster =
      is_fat32 ? bpb.ext.fat32.root_cluster : FAT_ROOT_CLUSTER;

  if (!path || path[0] == 0)
    return start_cluster;
  if (strcmp(path, "/") == 0)
    return root_cluster;

  uint32_t current_dir = start_cluster;
  if (path[0] == '/') {
    current_dir = root_cluster;
    while (*path == '/')
      path++;
  }
  if (*path == 0)
    return current_dir;

  char component[32];
  const char *p = path;
  while (*p) {
    int i = 0;
    while (*p && *p != '/') {
      if (i < 31)
        component[i++] = *p;
      p++;
    }
    component[i] = 0;

    if (i > 0) {
      fat_dir_entry_t entry;
      if (raw_find_in_dir(current_dir, component, &entry)) {
        if (entry.attributes & FAT_ATTR_DIRECTORY) {
          uint32_t next = get_entry_cluster(&entry);
          current_dir = (next == 0 && !is_fat32) ? FAT_ROOT_CLUSTER : next;
        } else {
          if (*p == '/')
            return 0xFFFFFFFF;
        }
      } else {
        return 0xFFFFFFFF;
      }
    }

    while (*p == '/')
      p++;
  }
  return current_dir;
}

int fat_find_file(const char *path, fat_dir_entry_t *out_entry) {
  uint32_t root_cluster =
      is_fat32 ? bpb.ext.fat32.root_cluster : FAT_ROOT_CLUSTER;
  char dir_path[128];
  strcpy(dir_path, path);
  char *last_slash = 0;
  for (int i = 0; dir_path[i]; i++)
    if (dir_path[i] == '/')
      last_slash = dir_path + i;

  uint32_t dir_cluster;
  const char *filename;

  if (last_slash) {
    if (last_slash == dir_path) {
      dir_cluster = root_cluster;
    } else {
      *last_slash = 0;
      dir_cluster = fat_resolve_path(dir_path, root_cluster);
    }
    filename = last_slash + 1;
  } else {
    dir_cluster = root_cluster;
    filename = path;
  }

  if (dir_cluster == 0xFFFFFFFF)
    return 0;
  return raw_find_in_dir(dir_cluster, filename, out_entry);
}

int fat_read_file(const char *path, uint8_t *buffer) {
  fat_dir_entry_t entry;
  if (!fat_find_file(path, &entry))
    return 0;
  uint32_t cluster = get_entry_cluster(&entry);
  uint32_t bytes_left = entry.file_size;
  uint32_t offset = 0;
  uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;

  while (cluster >= 2 && cluster < eof && bytes_left > 0) {
    uint32_t sector =
        first_data_sector + (cluster - 2) * bpb.sectors_per_cluster;
    for (int i = 0; i < bpb.sectors_per_cluster && bytes_left > 0; i++) {
      uint8_t sbuf[512];
      if (!fat_disk_read(sector + i, sbuf)) {
        buffer[offset] = 0;
        return offset;
      }
      uint32_t chunk = (bytes_left > 512) ? 512 : bytes_left;
      memcpy(buffer + offset, sbuf, chunk);
      offset += chunk;
      bytes_left -= chunk;
    }
    cluster = fat_get_next_cluster(cluster);
  }
  buffer[offset] = 0;
  return offset;
}

int fat_write_file(const char *path, const uint8_t *data, uint32_t size) {
  print_serial("FAT: Write file path='"); print_serial(path); print_serial("' size=");
  char nb[12]; k_itoa(size, nb); print_serial(nb); print_serial("\n");
  print_serial("FAT: write_file called with path=");
  print_serial(path);
  print_serial("\n");

  uint32_t root_cluster =
      is_fat32 ? bpb.ext.fat32.root_cluster : FAT_ROOT_CLUSTER;
  char dir_path[128];
  strcpy(dir_path, path);
  char *last_slash = 0;
  for (int i = 0; dir_path[i]; i++)
    if (dir_path[i] == '/')
      last_slash = dir_path + i;

  uint32_t dir_cluster;
  const char *filename;

  if (last_slash) {
    if (last_slash == dir_path) {
      dir_cluster = root_cluster;
    } else {
      *last_slash = 0;
      dir_cluster = fat_resolve_path(dir_path, root_cluster);
    }
    filename = last_slash + 1;
  } else {
    dir_cluster = root_cluster;
    filename = path;
  }

  if (dir_cluster == 0xFFFFFFFF) {
    print_serial("FAT: resolve_path failed\n");
    return 0;
  }
  char fat_name[11];
  to_fat_name(filename, fat_name);

  uint8_t buffer[512];
  uint32_t entry_sector = 0;
  int entry_index = -1;
  fat_dir_entry_t entry;
  int found = 0;

  if (!is_fat32 && dir_cluster == FAT_ROOT_CLUSTER) {
    for (int s = 0; s < root_dir_sectors; s++) {
      uint32_t slba = first_root_dir_sector + s;
      fat_disk_read(slba, buffer);
      fat_dir_entry_t *es = (fat_dir_entry_t *)buffer;
      for (int i = 0; i < 16; i++) {
        if ((uint8_t)es[i].filename[0] == 0x00 ||
            (uint8_t)es[i].filename[0] == 0xE5) {
          if (entry_index == -1) {
            entry_sector = slba;
            entry_index = i;
          }
          if ((uint8_t)es[i].filename[0] == 0x00) {
            found = -1;
            break;
          }
          continue;
        }
        if (memcmp(es[i].filename, fat_name, 11) == 0) {
          entry = es[i];
          entry_sector = slba;
          entry_index = i;
          found = 1;
          break;
        }
      }
      if (found == 1 || found == -1)
        break;
    }
  } else {
    uint32_t cluster = dir_cluster;
    uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;
    uint32_t last_cluster = cluster;
    while (cluster >= 2 && cluster < eof) {
      last_cluster = cluster;
      uint32_t base_sec =
          first_data_sector + (cluster - 2) * bpb.sectors_per_cluster;
      for (int s = 0; s < bpb.sectors_per_cluster; s++) {
        fat_disk_read(base_sec + s, buffer);
        fat_dir_entry_t *es = (fat_dir_entry_t *)buffer;
        for (int i = 0; i < 16; i++) {
          if ((uint8_t)es[i].filename[0] == 0x00 ||
              (uint8_t)es[i].filename[0] == 0xE5) {
            if (entry_index == -1) {
              entry_sector = base_sec + s;
              entry_index = i;
            }
            if ((uint8_t)es[i].filename[0] == 0x00) {
              found = -1;
              break;
            }
            continue;
          }
          if (memcmp(es[i].filename, fat_name, 11) == 0) {
            entry = es[i];
            entry_sector = base_sec + s;
            entry_index = i;
            found = 1;
            break;
          }
        }
        if (found == 1 || found == -1)
          break;
      }
      if (found == 1 || found == -1)
        break;
      cluster = fat_get_next_cluster(cluster);
    }

    if (entry_index == -1) {
      uint32_t new_cluster = fat_allocate_cluster();
      if (new_cluster >= 2) {
        fat_set_next_cluster(last_cluster, new_cluster);
        fat_set_next_cluster(new_cluster, is_fat32 ? 0x0FFFFFFF : 0xFFFF);

        uint8_t zero_buf[512];
        for (int j = 0; j < 512; j++)
          zero_buf[j] = 0;

        uint32_t new_sec =
            first_data_sector + (new_cluster - 2) * bpb.sectors_per_cluster;
        for (int i = 0; i < bpb.sectors_per_cluster; i++) {
          fat_disk_write(new_sec + i, zero_buf);
        }

        entry_sector = new_sec;
        entry_index = 0;
      }
    }
  }

  if (entry_index == -1)
    return 0;

  uint32_t old_cluster = (found == 1) ? get_entry_cluster(&entry) : 0xFFFFFFFF;

  if (found != 1 || get_entry_cluster(&entry) < 2) {
    uint32_t new_cluster = fat_allocate_cluster();
    if (new_cluster < 2) {
      print_serial("FAT: out of clusters\n");
      return 0;
    }
    if (found != 1) {
      memset(&entry, 0, sizeof(entry));
      memcpy(entry.filename, fat_name, 11);
    }
    set_entry_cluster(&entry, new_cluster);
  }

  uint32_t start_cluster = get_entry_cluster(&entry);
  uint32_t cluster = start_cluster;
  uint32_t left = size;
  uint32_t off = 0;
  uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;

  while (left > 0) {
    uint32_t sec = first_data_sector + (cluster - 2) * bpb.sectors_per_cluster;
    for (int i = 0; i < bpb.sectors_per_cluster && left > 0; i++) {
      uint8_t sbuf[512] = {0};
      uint32_t chunk = (left > 512) ? 512 : left;
      memcpy(sbuf, data + off, chunk);

      print_serial("FAT: writing sector LBA=");
      char buf[16];
      extern void k_itoa(int, char *);
      k_itoa(sec + i, buf);
      print_serial(buf);
      print_serial("\n");

      if (!fat_disk_write(sec + i, sbuf)) {
        print_serial("FAT: disk write failed\n");
        return 0;
      }
      off += chunk;
      left -= chunk;
    }
    if (left > 0) {
      uint32_t next = fat_get_next_cluster(cluster);
      if (next >= eof) {
        next = fat_allocate_cluster();
        fat_set_next_cluster(cluster, next);
        fat_set_next_cluster(next, is_fat32 ? 0x0FFFFFFF : 0xFFFF);
      }
      cluster = next;
    }
  }

  entry.file_size = size;
  fat_disk_read(entry_sector, buffer);
  ((fat_dir_entry_t *)buffer)[entry_index] = entry;
  if (!fat_disk_write(entry_sector, buffer)) {
    print_serial("FAT: directory entry write failed\n");
    return 0;
  }

  // Refresh the cached inode size so a reopen reads the new content instead of
  // the stale pre-write size. The dcache dentry shares this inode, so updating
  // it in place fixes both caches.
  extern inode_operations_t fat_inode_ops;
  extern void icache_update_inode(void *i_ops, uint32_t old_inode_no, uint32_t new_inode_no, uint32_t new_size);
  if (old_cluster != 0xFFFFFFFF) {
    icache_update_inode(&fat_inode_ops, old_cluster, start_cluster, size);
  }

  print_serial("FAT: write_file succeeded\n");
  return 1;
}

int fat_delete_file(const char *path) {
  uint32_t root_cluster =
      is_fat32 ? bpb.ext.fat32.root_cluster : FAT_ROOT_CLUSTER;
  char dir_path[128];
  strcpy(dir_path, path);
  char *last_slash = 0;
  for (int i = 0; dir_path[i]; i++)
    if (dir_path[i] == '/')
      last_slash = dir_path + i;

  uint32_t dir_cluster;
  const char *filename;

  if (last_slash) {
    if (last_slash == dir_path) {
      dir_cluster = root_cluster;
    } else {
      *last_slash = 0;
      dir_cluster = fat_resolve_path(dir_path, root_cluster);
    }
    filename = last_slash + 1;
  } else {
    dir_cluster = root_cluster;
    filename = path;
  }

  if (dir_cluster == 0xFFFFFFFF)
    return 0;
  char fat_name[11];
  to_fat_name(filename, fat_name);

  uint8_t buffer[512];
  uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;

  if (!is_fat32 && dir_cluster == FAT_ROOT_CLUSTER) {
    for (int s = 0; s < root_dir_sectors; s++) {
      uint32_t slba = first_root_dir_sector + s;
      fat_disk_read(slba, buffer);
      fat_dir_entry_t *es = (fat_dir_entry_t *)buffer;
      for (int i = 0; i < 16; i++) {
        if (memcmp(es[i].filename, fat_name, 11) == 0) {
          uint32_t c = get_entry_cluster(&es[i]);
          es[i].filename[0] = 0xE5;
          fat_disk_write(slba, buffer);
          while (c >= 2 && c < eof) {
            uint32_t next = fat_get_next_cluster(c);
            fat_set_next_cluster(c, 0);
            c = next;
          }
          return 1;
        }
      }
    }
  } else {
    uint32_t cluster = dir_cluster;
    while (cluster >= 2 && cluster < eof) {
      uint32_t base_sec =
          first_data_sector + (cluster - 2) * bpb.sectors_per_cluster;
      for (int s = 0; s < bpb.sectors_per_cluster; s++) {
        fat_disk_read(base_sec + s, buffer);
        fat_dir_entry_t *es = (fat_dir_entry_t *)buffer;
        for (int i = 0; i < 16; i++) {
          if (memcmp(es[i].filename, fat_name, 11) == 0) {
            uint32_t c = get_entry_cluster(&es[i]);
            es[i].filename[0] = 0xE5;
            fat_disk_write(base_sec + s, buffer);
            while (c >= 2 && c < eof) {
              uint32_t next = fat_get_next_cluster(c);
              fat_set_next_cluster(c, 0);
              c = next;
            }
            return 1;
          }
        }
      }
      cluster = fat_get_next_cluster(cluster);
    }
  }
  return 0;
}

int fat_mkdir(const char *path) {
  uint32_t root_cluster =
      is_fat32 ? bpb.ext.fat32.root_cluster : FAT_ROOT_CLUSTER;
  char dir_path[128];
  strcpy(dir_path, path);
  char *last_slash = 0;
  for (int i = 0; dir_path[i]; i++)
    if (dir_path[i] == '/')
      last_slash = dir_path + i;

  uint32_t parent_cluster;
  const char *dirname;

  if (last_slash) {
    if (last_slash == dir_path) {
      parent_cluster = root_cluster;
    } else {
      *last_slash = 0;
      parent_cluster = fat_resolve_path(dir_path, root_cluster);
    }
    dirname = last_slash + 1;
  } else {
    parent_cluster = root_cluster;
    dirname = path;
  }

  if (parent_cluster == 0xFFFFFFFF || !dirname || dirname[0] == 0)
    return 0;

  // Check if already exists
  if (raw_find_in_dir(parent_cluster, dirname, 0)) {
    print_serial("FAT: mkdir failed, name already exists\n");
    return 0;
  }

  uint32_t new_cluster = fat_allocate_cluster();
  if (new_cluster == 0)
    return 0;
  fat_set_next_cluster(new_cluster, is_fat32 ? 0x0FFFFFFF : 0xFFFF);

  uint8_t dir_buf[512];
  memset(dir_buf, 0, 512);
  fat_dir_entry_t *des = (fat_dir_entry_t *)dir_buf;
  memcpy(des[0].filename, ".          ", 11);
  des[0].attributes = FAT_ATTR_DIRECTORY;
  set_entry_cluster(&des[0], new_cluster);
  memcpy(des[1].filename, "..         ", 11);
  des[1].attributes = FAT_ATTR_DIRECTORY;
  set_entry_cluster(&des[1], (parent_cluster == root_cluster && !is_fat32)
                                 ? 0
                                 : parent_cluster);

  uint32_t dir_sec =
      first_data_sector + (new_cluster - 2) * bpb.sectors_per_cluster;
  fat_disk_write(dir_sec, dir_buf);
  memset(dir_buf, 0, 512);
  for (int i = 1; i < bpb.sectors_per_cluster; i++) {
    fat_disk_write(dir_sec + i, dir_buf);
  }

  char fat_name[11];
  to_fat_name(dirname, fat_name);

  uint8_t sbuf[512];
  if (!is_fat32 && parent_cluster == FAT_ROOT_CLUSTER) {
    for (int s = 0; s < root_dir_sectors; s++) {
      uint32_t slba = first_root_dir_sector + s;
      fat_disk_read(slba, sbuf);
      fat_dir_entry_t *entries = (fat_dir_entry_t *)sbuf;
      for (int i = 0; i < 16; i++) {
        if ((uint8_t)entries[i].filename[0] == 0x00 ||
            (uint8_t)entries[i].filename[0] == 0xE5) {
          memset(&entries[i], 0, sizeof(fat_dir_entry_t));
          memcpy(entries[i].filename, fat_name, 11);
          entries[i].attributes = FAT_ATTR_DIRECTORY;
          set_entry_cluster(&entries[i], new_cluster);
          fat_disk_write(slba, sbuf);
          return 1;
        }
      }
    }
  } else {
    uint32_t pc = parent_cluster;
    uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;
    while (pc >= 2 && pc < eof) {
      uint32_t base = first_data_sector + (pc - 2) * bpb.sectors_per_cluster;
      for (int s = 0; s < bpb.sectors_per_cluster; s++) {
        fat_disk_read(base + s, sbuf);
        fat_dir_entry_t *entries = (fat_dir_entry_t *)sbuf;
        for (int i = 0; i < 16; i++) {
          if ((uint8_t)entries[i].filename[0] == 0x00 ||
              (uint8_t)entries[i].filename[0] == 0xE5) {
            memset(&entries[i], 0, sizeof(fat_dir_entry_t));
            memcpy(entries[i].filename, fat_name, 11);
            entries[i].attributes = FAT_ATTR_DIRECTORY;
            set_entry_cluster(&entries[i], new_cluster);
            fat_disk_write(base + s, sbuf);
            return 1;
          }
        }
      }
      pc = fat_get_next_cluster(pc);
    }
  }
  fat_set_next_cluster(new_cluster, 0);
  return 0;
}

int fat_list_files_str_dir(uint32_t dir_cluster, char *buffer, int max_len) {
  uint8_t sbuf[512];
  int pos = 0;
  if (!is_fat32 && dir_cluster == FAT_ROOT_CLUSTER) {
    for (int s = 0; s < root_dir_sectors && pos < max_len - 15; s++) {
      fat_disk_read(first_root_dir_sector + s, sbuf);
      fat_dir_entry_t *es = (fat_dir_entry_t *)sbuf;
      for (int i = 0; i < 16 && pos < max_len - 15; i++) {
        if ((uint8_t)es[i].filename[0] == 0x00) {
          buffer[pos] = 0;
          return pos;
        }
        if ((uint8_t)es[i].filename[0] == 0xE5 ||
            (es[i].attributes & FAT_ATTR_VOLUME_ID))
          continue;
        for (int j = 0; j < 8; j++)
          if (es[i].filename[j] != ' ')
            buffer[pos++] = es[i].filename[j];
        if (es[i].ext[0] != ' ') {
          buffer[pos++] = '.';
          for (int j = 0; j < 3; j++)
            if (es[i].ext[j] != ' ')
              buffer[pos++] = es[i].ext[j];
        }
        if (es[i].attributes & FAT_ATTR_DIRECTORY)
          buffer[pos++] = '/';
        buffer[pos++] = '\n';
      }
    }
  } else {
    uint32_t c = dir_cluster;
    uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;
    while (c >= 2 && c < eof && pos < max_len - 15) {
      uint32_t base = first_data_sector + (c - 2) * bpb.sectors_per_cluster;
      for (int s = 0; s < bpb.sectors_per_cluster && pos < max_len - 15; s++) {
        fat_disk_read(base + s, sbuf);
        fat_dir_entry_t *es = (fat_dir_entry_t *)sbuf;
        for (int i = 0; i < 16 && pos < max_len - 15; i++) {
          if ((uint8_t)es[i].filename[0] == 0x00) {
            buffer[pos] = 0;
            return pos;
          }
          if ((uint8_t)es[i].filename[0] == 0xE5 ||
              (es[i].attributes & FAT_ATTR_VOLUME_ID))
            continue;
          for (int j = 0; j < 8; j++)
            if (es[i].filename[j] != ' ')
              buffer[pos++] = es[i].filename[j];
          if (es[i].ext[0] != ' ') {
            buffer[pos++] = '.';
            for (int j = 0; j < 3; j++)
              if (es[i].ext[j] != ' ')
                buffer[pos++] = es[i].ext[j];
          }
          if (es[i].attributes & FAT_ATTR_DIRECTORY)
            buffer[pos++] = '/';
          buffer[pos++] = '\n';
        }
      }
      c = fat_get_next_cluster(c);
    }
  }
  buffer[pos] = 0;
  return pos;
}

int fat_list_files_gui_dir(uint32_t dir_cluster, FileInfo *buffer,
                           int max_files) {
  uint8_t sbuf[512];
  int count = 0;
  if (buffer) {
    memset(buffer, 0, max_files * sizeof(FileInfo));
    char dbg[64];
    strcpy(dbg, "FAT: Listing dir, FileInfo size=");
    char num[16];
    k_itoa(sizeof(FileInfo), num);
    strcat(dbg, num);
    strcat(dbg, "\n");
    print_serial(dbg);
  }
  if (!is_fat32 && dir_cluster == FAT_ROOT_CLUSTER) {
    for (int s = 0; s < root_dir_sectors && count < max_files; s++) {
      fat_disk_read(first_root_dir_sector + s, sbuf);
      fat_dir_entry_t *es = (fat_dir_entry_t *)sbuf;
      for (int i = 0; i < 16 && count < max_files; i++) {
        if ((uint8_t)es[i].filename[0] == 0x00)
          return count;
        if ((uint8_t)es[i].filename[0] == 0xE5 ||
            (es[i].attributes & FAT_ATTR_VOLUME_ID))
          continue;
        int p = 0;
        for (int j = 0; j < 8; j++)
          if (es[i].filename[j] != ' ')
            buffer[count].name[p++] = es[i].filename[j];
        if (es[i].ext[0] != ' ') {
          buffer[count].name[p++] = '.';
          for (int j = 0; j < 3; j++)
            if (es[i].ext[j] != ' ')
              buffer[count].name[p++] = es[i].ext[j];
        }
        buffer[count].name[p] = 0;
        if (p > 0) {
          buffer[count].size = es[i].file_size;
          buffer[count].is_dir =
              (es[i].attributes & FAT_ATTR_DIRECTORY) ? 1 : 0;
          count++;
        }
      }
    }
  } else {
    uint32_t c = dir_cluster;
    uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;
    while (c >= 2 && c < eof && count < max_files) {
      uint32_t base = first_data_sector + (c - 2) * bpb.sectors_per_cluster;
      for (int s = 0; s < bpb.sectors_per_cluster && count < max_files; s++) {
        fat_disk_read(base + s, sbuf);
        fat_dir_entry_t *es = (fat_dir_entry_t *)sbuf;
        for (int i = 0; i < 16 && count < max_files; i++) {
          if ((uint8_t)es[i].filename[0] == 0x00)
            return count;
          if ((uint8_t)es[i].filename[0] == 0xE5 ||
              (es[i].attributes & FAT_ATTR_VOLUME_ID))
            continue;
          int p = 0;
          for (int j = 0; j < 8; j++)
            if (es[i].filename[j] != ' ')
              buffer[count].name[p++] = es[i].filename[j];
          if (es[i].ext[0] != ' ') {
            buffer[count].name[p++] = '.';
            for (int j = 0; j < 3; j++)
              if (es[i].ext[j] != ' ')
                buffer[count].name[p++] = es[i].ext[j];
          }
          buffer[count].name[p] = 0;
          if (p > 0) {
            buffer[count].is_dir =
                (es[i].attributes & FAT_ATTR_DIRECTORY) ? 1 : 0;
            count++;
          }
        }
      }
      c = fat_get_next_cluster(c);
    }
  }
  return count;
}

static int fat_vfs_read(vfs_inode_t *inode, file_handle_t *file, uint32_t offset, uint32_t size,
                        uint8_t *buffer) {
  if (!inode || inode->inode_no < 2) return -1;

  uint32_t file_size = inode->size;
  if (offset >= file_size) return 0; // EOF

  // Clamp size to what's available
  if (offset + size > file_size)
    size = file_size - offset;
  if (size == 0) return 0;

  uint32_t cluster = inode->inode_no;
  uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;
  uint32_t cluster_size = bpb.sectors_per_cluster * 512;

  // Skip clusters until we reach the one containing 'offset'
  uint32_t skip_bytes = offset;
  while (skip_bytes >= cluster_size && cluster >= 2 && cluster < eof) {
    cluster = fat_get_next_cluster(cluster);
    skip_bytes -= cluster_size;
  }

  if (cluster < 2 || cluster >= eof) return 0;

  // Now read data starting from 'skip_bytes' within the current cluster
  uint32_t total_read = 0;
  while (cluster >= 2 && cluster < eof && total_read < size) {
    uint32_t sector = first_data_sector + (cluster - 2) * bpb.sectors_per_cluster;
    int start_sector_in_cluster = skip_bytes / 512;
    uint32_t byte_in_sector = skip_bytes % 512;

    for (int i = start_sector_in_cluster; i < bpb.sectors_per_cluster && total_read < size; i++) {
      uint8_t sbuf[512];
      if (!fat_disk_read(sector + i, sbuf))
        return total_read;

      uint32_t copy_start = byte_in_sector;
      uint32_t avail = 512 - copy_start;
      uint32_t need = size - total_read;
      uint32_t chunk = (avail < need) ? avail : need;

      memcpy(buffer + total_read, sbuf + copy_start, chunk);
      total_read += chunk;
      byte_in_sector = 0; // Only the first sector has a sub-sector offset
    }
    skip_bytes = 0; // Only the first cluster has a skip
    cluster = fat_get_next_cluster(cluster);
  }
  return total_read;
}

static vfs_dentry_t *fat_get_vfs_node(fat_dir_entry_t *entry) {
  vfs_dentry_t *dentry = (vfs_dentry_t *)kmalloc(sizeof(vfs_dentry_t));
  memset(dentry, 0, sizeof(vfs_dentry_t));

  int p = 0;
  for (int j = 0; j < 8; j++)
    if (entry->filename[j] != ' ')
      dentry->name[p++] = entry->filename[j];
  if (entry->ext[0] != ' ') {
    dentry->name[p++] = '.';
    for (int j = 0; j < 3; j++)
      if (entry->ext[j] != ' ')
        dentry->name[p++] = entry->ext[j];
  }
  dentry->name[p] = 0;
  
  uint32_t cluster = get_entry_cluster(entry);
  extern inode_operations_t fat_inode_ops;
  extern file_operations_t fat_file_ops;
  
  vfs_inode_t *cached_inode = icache_lookup(&fat_inode_ops, cluster);
  vfs_inode_t *inode = 0;
  
  if (cached_inode) {
    inode = cached_inode;
    inode->refcount++;
    if (!(entry->attributes & FAT_ATTR_READ_ONLY)) {
      if (!(entry->attributes & FAT_ATTR_DIRECTORY)) {
        inode->mode = (inode->mode & ~0777) | 0666;
      }
    }
  } else {
    inode = (vfs_inode_t *)kmalloc(sizeof(vfs_inode_t));
    memset(inode, 0, sizeof(vfs_inode_t));
    inode->size = entry->file_size;
    inode->inode_no = cluster;
    if (entry->attributes & FAT_ATTR_READ_ONLY) {
      inode->mode = (entry->attributes & FAT_ATTR_DIRECTORY) ? (VFS_DIRECTORY | 0555) : (VFS_FILE | 0444);
    } else {
      inode->mode = (entry->attributes & FAT_ATTR_DIRECTORY) ? (VFS_DIRECTORY | 0777) : (VFS_FILE | 0666);
    }
    inode->i_ops = &fat_inode_ops;
    inode->f_ops = &fat_file_ops;
    inode->refcount = 1;
    icache_add(&fat_inode_ops, inode);
  }
  
  dentry->inode = inode;
  return dentry;
}

static vfs_dentry_t *fat_vfs_readdir(vfs_inode_t *inode, uint32_t index) {
  if (!(inode->mode & VFS_DIRECTORY))
    return 0;
  uint32_t dir_cluster = inode->inode_no;
  uint8_t sbuf[512];
  uint32_t count = 0;
  if (!is_fat32 && dir_cluster == FAT_ROOT_CLUSTER) {
    for (int s = 0; s < root_dir_sectors; s++) {
      fat_disk_read(first_root_dir_sector + s, sbuf);
      fat_dir_entry_t *es = (fat_dir_entry_t *)sbuf;
      for (int i = 0; i < 16; i++) {
        if ((uint8_t)es[i].filename[0] == 0x00)
          return 0;
        if ((uint8_t)es[i].filename[0] == 0xE5 ||
            (es[i].attributes & FAT_ATTR_VOLUME_ID))
          continue;
        if (count == index)
          return fat_get_vfs_node(&es[i]);
        count++;
      }
    }
  } else {
    uint32_t c = dir_cluster;
    uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;
    while (c >= 2 && c < eof) {
      uint32_t base = first_data_sector + (c - 2) * bpb.sectors_per_cluster;
      for (int s = 0; s < bpb.sectors_per_cluster; s++) {
        fat_disk_read(base + s, sbuf);
        fat_dir_entry_t *es = (fat_dir_entry_t *)sbuf;
        for (int i = 0; i < 16; i++) {
          if ((uint8_t)es[i].filename[0] == 0x00)
            return 0;
          if ((uint8_t)es[i].filename[0] == 0xE5 ||
              (es[i].attributes & FAT_ATTR_VOLUME_ID))
            continue;
          if (count == index)
            return fat_get_vfs_node(&es[i]);
          count++;
        }
      }
      c = fat_get_next_cluster(c);
    }
  }
  return 0;
}

static vfs_dentry_t *fat_vfs_finddir(vfs_inode_t *dir, const char *name) {
  if (!(dir->mode & VFS_DIRECTORY))
    return 0;
  fat_dir_entry_t entry;
  if (raw_find_in_dir(dir->inode_no, name, &entry)) {
    return fat_get_vfs_node(&entry);
  }
  return 0;
}

int fat_sync_dir_entry(vfs_inode_t *inode, const char *name) {
  if (!inode) return -1;
  uint8_t buffer[512];
  char fat_name[11];
  int has_name = 0;
  if (name && name[0]) {
    to_fat_name(name, fat_name);
    has_name = 1;
  }
  uint32_t cluster = inode->inode_no;
  uint32_t new_size = inode->size;
  
  if (!is_fat32) {
    for (uint32_t sector = 0; sector < root_dir_sectors; sector++) {
      uint32_t slba = first_root_dir_sector + sector;
      if (!fat_disk_read(slba, buffer)) break;
      fat_dir_entry_t *entries = (fat_dir_entry_t *)buffer;
      for (int i = 0; i < 16; i++) {
        if ((uint8_t)entries[i].filename[0] == 0x00) break;
        if ((uint8_t)entries[i].filename[0] == 0xE5) continue;
        uint32_t e_cluster = get_entry_cluster(&entries[i]);
        int match = 0;
        if (has_name && memcmp(entries[i].filename, fat_name, 11) == 0) match = 1;
        else if (cluster >= 2 && e_cluster == cluster) match = 1;
        if (match) {
          set_entry_cluster(&entries[i], cluster);
          entries[i].file_size = new_size;
          fat_disk_write(slba, buffer);
          return 0;
        }
      }
    }
  } else {
    uint32_t dir_c = bpb.ext.fat32.root_cluster;
    uint32_t eof = 0x0FFFFFF8;
    while (dir_c >= 2 && dir_c < eof) {
      uint32_t base_sec = first_data_sector + (dir_c - 2) * bpb.sectors_per_cluster;
      for (int s = 0; s < bpb.sectors_per_cluster; s++) {
        uint32_t slba = base_sec + s;
        if (!fat_disk_read(slba, buffer)) break;
        fat_dir_entry_t *entries = (fat_dir_entry_t *)buffer;
        for (int i = 0; i < 16; i++) {
          if ((uint8_t)entries[i].filename[0] == 0x00) break;
          if ((uint8_t)entries[i].filename[0] == 0xE5) continue;
          uint32_t e_cluster = get_entry_cluster(&entries[i]);
          int match = 0;
          if (has_name && memcmp(entries[i].filename, fat_name, 11) == 0) match = 1;
          else if (cluster >= 2 && e_cluster == cluster) match = 1;
          if (match) {
            set_entry_cluster(&entries[i], cluster);
            entries[i].file_size = new_size;
            fat_disk_write(slba, buffer);
            return 0;
          }
        }
      }
      dir_c = fat_get_next_cluster(dir_c);
    }
  }
  return -1;
}

void fat_truncate_inode(vfs_inode_t *inode, const char *name) {
  if (!inode) return;
  if (inode->inode_no >= 2) {
    uint32_t c = inode->inode_no;
    uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;
    uint32_t next = fat_get_next_cluster(c);
    fat_set_next_cluster(c, is_fat32 ? 0x0FFFFFFF : 0xFFFF);
    while (next >= 2 && next < eof) {
      uint32_t n = fat_get_next_cluster(next);
      fat_set_next_cluster(next, 0);
      next = n;
    }
  }
  inode->size = 0;
  fat_sync_dir_entry(inode, name);
}

static int fat_vfs_write(vfs_inode_t *inode, file_handle_t *file, uint32_t offset, uint32_t size,
                         const uint8_t *buffer) {
  if (!inode || !buffer) return -1;
  if (size == 0) return 0;

  uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;
  uint32_t cluster_size = bpb.sectors_per_cluster * 512;
  if (cluster_size == 0) return -1;

  if (inode->inode_no < 2) {
    uint32_t new_cluster = fat_allocate_cluster();
    if (new_cluster < 2) {
      print_serial("FAT: out of clusters\n");
      return -1;
    }
    inode->inode_no = new_cluster;
  }

  uint32_t cluster = inode->inode_no;
  uint32_t skip_bytes = offset;

  while (skip_bytes >= cluster_size) {
    uint32_t next = fat_get_next_cluster(cluster);
    if (next < 2 || next >= eof) {
      next = fat_allocate_cluster();
      if (next < 2) {
        print_serial("FAT: out of clusters extending chain\n");
        return -1;
      }
      fat_set_next_cluster(cluster, next);
      uint8_t zero_sec[512] = {0};
      uint32_t zsec = first_data_sector + (next - 2) * bpb.sectors_per_cluster;
      for (int s = 0; s < bpb.sectors_per_cluster; s++) {
        fat_disk_write(zsec + s, zero_sec);
      }
    }
    cluster = next;
    skip_bytes -= cluster_size;
  }

  uint32_t total_written = 0;
  while (total_written < size && cluster >= 2 && cluster < eof) {
    uint32_t sector = first_data_sector + (cluster - 2) * bpb.sectors_per_cluster;
    int start_sec = skip_bytes / 512;
    uint32_t byte_in_sec = skip_bytes % 512;

    for (int i = start_sec; i < bpb.sectors_per_cluster && total_written < size; i++) {
      uint8_t sbuf[512];
      uint32_t avail = 512 - byte_in_sec;
      uint32_t need = size - total_written;
      uint32_t chunk = (avail < need) ? avail : need;

      if (byte_in_sec > 0 || chunk < 512) {
        if (!fat_disk_read(sector + i, sbuf)) {
          goto done_write;
        }
      }

      memcpy(sbuf + byte_in_sec, buffer + total_written, chunk);

      if (!fat_disk_write(sector + i, sbuf)) {
        goto done_write;
      }

      total_written += chunk;
      byte_in_sec = 0;
    }
    skip_bytes = 0;

    if (total_written < size) {
      uint32_t next = fat_get_next_cluster(cluster);
      if (next < 2 || next >= eof) {
        next = fat_allocate_cluster();
        if (next < 2) {
          print_serial("FAT: out of clusters while writing\n");
          break;
        }
        fat_set_next_cluster(cluster, next);
      }
      cluster = next;
    }
  }

done_write:
  if (offset + total_written > inode->size) {
    inode->size = offset + total_written;
  }

  const char *name = (file && file->dentry) ? file->dentry->name : 0;
  fat_sync_dir_entry(inode, name);

  return total_written > 0 ? (int)total_written : (size == 0 ? 0 : -1);
}

static int fat_vfs_close(vfs_inode_t *inode, file_handle_t *file) {
  if (inode) {
    const char *name = (file && file->dentry) ? file->dentry->name : 0;
    fat_sync_dir_entry(inode, name);
  }
  return 0;
}

file_operations_t fat_file_ops = {
  fat_vfs_read,
  fat_vfs_write,
  0,
  fat_vfs_close,
  fat_vfs_readdir
};

inode_operations_t fat_inode_ops = {
  fat_vfs_finddir,
  0,
  0,
  0,
  0,  // create
  0   // rename
};

int fat_copy_file(const char *src, const char *dst) {
  print_serial("FAT: Copy file src='"); print_serial(src); print_serial("' dst='"); print_serial(dst); print_serial("'\n");
  fat_dir_entry_t entry;
  if (!fat_find_file(src, &entry)) {
    print_serial("FAT: Copy failed, src not found\n");
    return -1;
  }

  if (entry.attributes & FAT_ATTR_DIRECTORY)
    return -2; // Not a file

  uint32_t size = entry.file_size;
  if (size == 0) {
    uint8_t empty = 0;
    return fat_write_file(dst, &empty, 0) ? 0 : -1;
  }

  if (size > 16 * 1024 * 1024) {
    print_serial("FAT: Copy failed, file too large\n");
    return -3; 
  }

  uint8_t *data = (uint8_t *)kmalloc(size + 1);
  if (!data) {
    print_serial("FAT: Copy failed, OOM\n");
    return -1;
  }
  
  if (fat_read_file(src, data) != size) {
    print_serial("FAT: Copy failed, read error\n");
    kfree(data);
    return -1;
  }
  
  if (!fat_write_file(dst, data, size)) {
    print_serial("FAT: Copy failed, write error\n");
    kfree(data);
    return -1;
  }
  
  kfree(data);
  print_serial("FAT: Copy file successful\n");
  return 0;
}

int fat_copy_recursive(const char *src, const char *dst) {
  print_serial("FAT: Copy recursive src='"); print_serial(src); print_serial("' dst='"); print_serial(dst); print_serial("'\n");
  fat_dir_entry_t entry;
  if (!fat_find_file(src, &entry))
    return -1;

  if (!(entry.attributes & FAT_ATTR_DIRECTORY)) {
    return fat_copy_file(src, dst);
  }

  // It's a directory. Create destination.
  if (!fat_mkdir(dst)) {
    // If it already exists, that's okay, we can merge
  }

  // List files in source
  uint32_t dir_cluster = get_entry_cluster(&entry);
  if (dir_cluster == 0 && !is_fat32) dir_cluster = FAT_ROOT_CLUSTER;

  FileInfo *files = (FileInfo *)kmalloc(64 * sizeof(FileInfo));
  if (!files) return -1;
  int count = fat_list_files_gui_dir(dir_cluster, files, 64);

  for (int i = 0; i < count; i++) {
    if (strcmp(files[i].name, ".") == 0 || strcmp(files[i].name, "..") == 0)
      continue;

    char sub_src[256], sub_dst[256];
    strcpy(sub_src, src);
    if (sub_src[strlen(sub_src)-1] != '/') strcat(sub_src, "/");
    strcat(sub_src, files[i].name);

    strcpy(sub_dst, dst);
    if (sub_dst[strlen(sub_dst)-1] != '/') strcat(sub_dst, "/");
    strcat(sub_dst, files[i].name);

    fat_copy_recursive(sub_src, sub_dst);
  }

  kfree(files);
  return 0;
}

int fat_delete_recursive(const char *path) {
  fat_dir_entry_t entry;
  if (!fat_find_file(path, &entry))
    return -1;

  if (!(entry.attributes & FAT_ATTR_DIRECTORY)) {
    return fat_delete_file(path);
  }

  // It's a directory. Empty it first.
  uint32_t dir_cluster = get_entry_cluster(&entry);
  if (dir_cluster == 0 && !is_fat32) dir_cluster = FAT_ROOT_CLUSTER;

  FileInfo *files = (FileInfo *)kmalloc(64 * sizeof(FileInfo));
  if (!files) return -1;
  int count = fat_list_files_gui_dir(dir_cluster, files, 64);

  for (int i = 0; i < count; i++) {
    if (strcmp(files[i].name, ".") == 0 || strcmp(files[i].name, "..") == 0)
      continue;

    char sub_path[256];
    strcpy(sub_path, path);
    if (sub_path[strlen(sub_path)-1] != '/') strcat(sub_path, "/");
    strcat(sub_path, files[i].name);

    fat_delete_recursive(sub_path);
  }

  kfree(files);
  // Now delete the directory itself (fat_delete_file handles directories too)
  return fat_delete_file(path);
}

int fat_move_file(const char *src, const char *dst) {
  print_serial("FAT: Fast move src='"); print_serial(src); print_serial("' dst='"); print_serial(dst); print_serial("'\n");

  uint32_t root_cluster = is_fat32 ? bpb.ext.fat32.root_cluster : FAT_ROOT_CLUSTER;

  // 1. Resolve source parent directory and filename
  char src_dir[128];
  strcpy(src_dir, src);
  char *src_slash = 0;
  for (int i = 0; src_dir[i]; i++) {
    if (src_dir[i] == '/') src_slash = src_dir + i;
  }
  uint32_t src_dir_cluster;
  const char *src_filename;
  if (src_slash) {
    if (src_slash == src_dir) {
      src_dir_cluster = root_cluster;
    } else {
      *src_slash = 0;
      src_dir_cluster = fat_resolve_path(src_dir, root_cluster);
    }
    src_filename = src_slash + 1;
  } else {
    src_dir_cluster = root_cluster;
    src_filename = src;
  }

  if (src_dir_cluster == 0xFFFFFFFF) {
    print_serial("FAT move: src dir resolve failed\n");
    return -1;
  }

  // 2. Resolve destination parent directory and filename
  char dst_dir[128];
  strcpy(dst_dir, dst);
  char *dst_slash = 0;
  for (int i = 0; dst_dir[i]; i++) {
    if (dst_dir[i] == '/') dst_slash = dst_dir + i;
  }
  uint32_t dst_dir_cluster;
  const char *dst_filename;
  if (dst_slash) {
    if (dst_slash == dst_dir) {
      dst_dir_cluster = root_cluster;
    } else {
      *dst_slash = 0;
      dst_dir_cluster = fat_resolve_path(dst_dir, root_cluster);
    }
    dst_filename = dst_slash + 1;
  } else {
    dst_dir_cluster = root_cluster;
    dst_filename = dst;
  }

  if (dst_dir_cluster == 0xFFFFFFFF) {
    print_serial("FAT move: dst dir resolve failed\n");
    return -1;
  }

  // 3. Find source entry in src_dir_cluster
  char src_fat_name[11];
  to_fat_name(src_filename, src_fat_name);

  uint8_t buffer[512];
  uint32_t src_entry_sector = 0;
  int src_entry_index = -1;
  fat_dir_entry_t src_entry;
  int found_src = 0;
  uint32_t eof = is_fat32 ? 0x0FFFFFF8 : 0xFFF8;

  if (!is_fat32 && src_dir_cluster == FAT_ROOT_CLUSTER) {
    for (int s = 0; s < root_dir_sectors; s++) {
      uint32_t slba = first_root_dir_sector + s;
      if (!fat_disk_read(slba, buffer)) break;
      fat_dir_entry_t *es = (fat_dir_entry_t *)buffer;
      for (int i = 0; i < 16; i++) {
        if ((uint8_t)es[i].filename[0] == 0x00) break;
        if ((uint8_t)es[i].filename[0] == 0xE5) continue;
        if (memcmp(es[i].filename, src_fat_name, 11) == 0) {
          src_entry = es[i];
          src_entry_sector = slba;
          src_entry_index = i;
          found_src = 1;
          break;
        }
      }
      if (found_src) break;
    }
  } else {
    uint32_t cluster = src_dir_cluster;
    while (cluster >= 2 && cluster < eof && !found_src) {
      uint32_t base_sec = first_data_sector + (cluster - 2) * bpb.sectors_per_cluster;
      for (int s = 0; s < bpb.sectors_per_cluster; s++) {
        uint32_t slba = base_sec + s;
        if (!fat_disk_read(slba, buffer)) break;
        fat_dir_entry_t *es = (fat_dir_entry_t *)buffer;
        for (int i = 0; i < 16; i++) {
          if ((uint8_t)es[i].filename[0] == 0x00) break;
          if ((uint8_t)es[i].filename[0] == 0xE5) continue;
          if (memcmp(es[i].filename, src_fat_name, 11) == 0) {
            src_entry = es[i];
            src_entry_sector = slba;
            src_entry_index = i;
            found_src = 1;
            break;
          }
        }
        if (found_src) break;
      }
      cluster = fat_get_next_cluster(cluster);
    }
  }

  if (!found_src) {
    print_serial("FAT move: src entry not found\n");
    return -1;
  }

  // If destination file already exists, delete it first
  fat_dir_entry_t existing_dst;
  if (raw_find_in_dir(dst_dir_cluster, dst_filename, &existing_dst)) {
    fat_delete_file(dst);
  }

  // 4. Find free slot in dst_dir_cluster
  char dst_fat_name[11];
  to_fat_name(dst_filename, dst_fat_name);

  uint32_t dst_entry_sector = 0;
  int dst_entry_index = -1;

  if (!is_fat32 && dst_dir_cluster == FAT_ROOT_CLUSTER) {
    for (int s = 0; s < root_dir_sectors; s++) {
      uint32_t slba = first_root_dir_sector + s;
      if (!fat_disk_read(slba, buffer)) break;
      fat_dir_entry_t *es = (fat_dir_entry_t *)buffer;
      for (int i = 0; i < 16; i++) {
        if ((uint8_t)es[i].filename[0] == 0x00 || (uint8_t)es[i].filename[0] == 0xE5) {
          dst_entry_sector = slba;
          dst_entry_index = i;
          break;
        }
      }
      if (dst_entry_index != -1) break;
    }
  } else {
    uint32_t cluster = dst_dir_cluster;
    uint32_t last_cluster = cluster;
    while (cluster >= 2 && cluster < eof && dst_entry_index == -1) {
      last_cluster = cluster;
      uint32_t base_sec = first_data_sector + (cluster - 2) * bpb.sectors_per_cluster;
      for (int s = 0; s < bpb.sectors_per_cluster; s++) {
        uint32_t slba = base_sec + s;
        if (!fat_disk_read(slba, buffer)) break;
        fat_dir_entry_t *es = (fat_dir_entry_t *)buffer;
        for (int i = 0; i < 16; i++) {
          if ((uint8_t)es[i].filename[0] == 0x00 || (uint8_t)es[i].filename[0] == 0xE5) {
            dst_entry_sector = slba;
            dst_entry_index = i;
            break;
          }
        }
        if (dst_entry_index != -1) break;
      }
      cluster = fat_get_next_cluster(cluster);
    }

    if (dst_entry_index == -1) {
      uint32_t new_cluster = fat_allocate_cluster();
      if (new_cluster >= 2) {
        fat_set_next_cluster(last_cluster, new_cluster);
        fat_set_next_cluster(new_cluster, is_fat32 ? 0x0FFFFFFF : 0xFFFF);
        uint8_t zero_buf[512] = {0};
        uint32_t new_sec = first_data_sector + (new_cluster - 2) * bpb.sectors_per_cluster;
        for (int i = 0; i < bpb.sectors_per_cluster; i++) {
          fat_disk_write(new_sec + i, zero_buf);
        }
        dst_entry_sector = new_sec;
        dst_entry_index = 0;
      }
    }
  }

  if (dst_entry_index == -1) {
    print_serial("FAT move: dst dir full\n");
    return -1;
  }

  // 5. Write destination directory entry pointing to same cluster chain & size
  fat_dir_entry_t new_entry = src_entry;
  memcpy(new_entry.filename, dst_fat_name, 11);

  fat_disk_read(dst_entry_sector, buffer);
  ((fat_dir_entry_t *)buffer)[dst_entry_index] = new_entry;
  if (!fat_disk_write(dst_entry_sector, buffer)) {
    print_serial("FAT move: dst entry write failed\n");
    return -1;
  }

  // 6. Mark source directory entry as deleted (0xE5) WITHOUT freeing its clusters
  fat_disk_read(src_entry_sector, buffer);
  ((fat_dir_entry_t *)buffer)[src_entry_index].filename[0] = 0xE5;
  fat_disk_write(src_entry_sector, buffer);

  // 7. If moving a directory, update its ".." parent cluster entry
  if (src_entry.attributes & FAT_ATTR_DIRECTORY) {
    uint32_t dir_c = get_entry_cluster(&src_entry);
    if (dir_c >= 2 && dir_c < eof) {
      uint32_t dsec = first_data_sector + (dir_c - 2) * bpb.sectors_per_cluster;
      if (fat_disk_read(dsec, buffer)) {
        fat_dir_entry_t *des = (fat_dir_entry_t *)buffer;
        if (des[1].filename[0] == '.' && des[1].filename[1] == '.') {
          uint32_t parent_c = (dst_dir_cluster == root_cluster && !is_fat32) ? 0 : dst_dir_cluster;
          set_entry_cluster(&des[1], parent_c);
          fat_disk_write(dsec, buffer);
        }
      }
    }
  }

  print_serial("FAT: Move file succeeded!\n");
  return 0;
}
uint32_t fat_get_total_size() {
  return (bpb.total_sectors_short != 0 ? bpb.total_sectors_short
                                       : bpb.total_sectors_long) *
         512;
}

uint32_t fat_get_used_size() {
  // Basic approximation for now
  static uint32_t cached_used = 0;
  static uint32_t call_count = 0;

  // Refresh every 100 calls to avoid linker issue with timer_ticks for now
  if (cached_used != 0 && (call_count++ % 100 != 0))
    return cached_used;

  // For now, just return a fake increasing value or a fixed percentage
  cached_used = (first_data_sector * 512) + (128 * 1024);
  return cached_used;
}
