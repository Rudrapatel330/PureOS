#ifndef SHELLBAR_COLOR_H
#define SHELLBAR_COLOR_H

#include <stdint.h>

// Dynamic shellbar color extracted from the current wallpaper.
// These globals are updated every time the wallpaper changes.
extern uint32_t g_shellbar_color;   // Main background  (e.g. 0xFFE8E4E0)
extern uint32_t g_shellbar_border;  // Darker border     (e.g. 0xFF80756C)
extern uint32_t g_shellbar_pill;    // Lighter pill/accent

// Recalculate all three colors by sampling the wallpaper buffer.
// Call this after a wallpaper has been fully rendered into `wallpaper`.
void shellbar_color_update(const uint32_t *wallpaper, int w, int h);

#endif
