#ifndef ACTION_CENTER_H
#define ACTION_CENTER_H

#include <stdint.h>

#define AC_TAB_DASHBOARD    0
#define AC_TAB_MEDIA        1
#define AC_TAB_PERFORMANCE  2
#define AC_TAB_WORKSPACES   3
#define AC_TAB_COUNT        4

// Media playback state for the "Now Playing" widget
typedef struct {
    char title[64];
    char artist[64];
    char album[64];
    int  elapsed_sec;    // Current playback position in seconds
    int  total_sec;      // Total track duration in seconds
    int  is_playing;     // 1 = playing, 0 = paused
} ac_media_info_t;

extern int action_center_is_open;

void action_center_toggle(void);
void action_center_draw(uint32_t *buffer, int clip_x, int clip_y, int clip_w, int clip_h);
int  action_center_handle_mouse(int mx, int my, int buttons);
int  action_center_is_active(void);
int  action_center_is_animating(void);
void action_center_tick_animation(float dt);
void action_center_get_rect(int *x, int *y, int *w, int *h);

// Update the media info displayed in the Media tab
void action_center_set_media(const ac_media_info_t *info);

#endif
