#ifndef SOUND_HDA_H
#define SOUND_HDA_H

#include <stdint.h>

int hda_init(uint8_t bus, uint8_t slot, uint8_t func);
void hda_shutdown(void);

#endif // SOUND_HDA_H
