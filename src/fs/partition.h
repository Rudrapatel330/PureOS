#ifndef PARTITION_H
#define PARTITION_H

#include <stdint.h>

// Returns LBA offset of first FAT partition found, or 0 if none
uint32_t partition_find_fat(void);

#endif
