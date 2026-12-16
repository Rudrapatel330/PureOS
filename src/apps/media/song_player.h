#ifndef SONG_PLAYER_H
#define SONG_PLAYER_H

#include <stdint.h>
#include "../../kernel/wm/window.h"

extern window_t *song_player_win;

int         song_player_is_active(void);
const char* song_player_get_title(void);
const char* song_player_get_subtitle(void);
int         song_player_get_is_playing(void);
void        song_player_get_cover(const uint32_t **out_pixels, int *out_w, int *out_h);
void        song_player_toggle_playback(void);
void        song_player_play_prev(void);
void        song_player_play_next(void);

#endif
