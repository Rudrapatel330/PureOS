#ifndef _NOTIFICATION_H_
#define _NOTIFICATION_H_

#include <stdint.h>
#include "../kernel/wm/window.h"

// Public Notification API
void notification_init(void);
void notification_show(const char *title, const char *subtitle, const char *action_hint, int action_type);
void notification_dismiss(void);
int  notification_is_active(void);
void notification_draw(uint32_t *buffer, rect_t clip);
int  notification_handle_mouse(int mx, int my, int buttons);

#endif // _NOTIFICATION_H_
