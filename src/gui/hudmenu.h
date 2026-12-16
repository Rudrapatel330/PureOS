#ifndef HUDMENU_H
#define HUDMENU_H

#include <stdint.h>
#include "../kernel/wm/window.h" // for rect_t

#define HUD_MODE_LIST 0
#define HUD_MODE_MINIMIZE 1
#define HUD_MODE_WALLPAPER 2

void hudmenu_init(void);
void hudmenu_toggle(void);
void hudmenu_show(int mode);
void hudmenu_hide(void);
int hudmenu_is_active(void);
int hudmenu_is_open(void);
int hudmenu_is_animating(void);
void hudmenu_tick_animation(float dt);
int hudmenu_handle_mouse(int mx, int my, int buttons);
int hudmenu_handle_key(int key, char ascii);
void hudmenu_draw(uint32_t *buffer, rect_t clip);
int hudmenu_get_x(void);
int hudmenu_get_y(void);
int hudmenu_get_w(void);
int hudmenu_get_h(void);
void hudmenu_invalidate(void);

#endif // HUDMENU_H
