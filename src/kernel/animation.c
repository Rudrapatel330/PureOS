#include "animation.h"
#include "anim.h"
#include "window.h"

// Unified animation wrapper: Bridges legacy animation API directly onto anim.c engine
static Animation legacy_animations[MAX_ANIMATIONS];

void animation_init(void) {
  for (int i = 0; i < MAX_ANIMATIONS; i++) {
    legacy_animations[i].active = 0;
    legacy_animations[i].target_win = 0;
  }
}

void animation_start_window_open(Window *win, int start_x, int start_y, int duration) {
  if (!win)
    return;

  float dur = (duration > 0) ? (float)duration * 0.016f : 0.3f;
  if (dur < 0.1f) dur = 0.1f;
  if (dur > 1.0f) dur = 1.0f;

  win->is_animating = 1;
  win->anim_mode = 0;

  extern void winmgr_init_mesh(window_t *win);
  winmgr_init_mesh(win);

  anim_start(&win->anim_x, (float)start_x, (float)win->x, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_y, (float)start_y, (float)win->y, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_w, 32.0f, (float)win->width, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_h, 32.0f, (float)win->height, dur, EASE_OUT_QUAD);
}

void animation_start_window_close(Window *win, int dest_x, int dest_y, int duration) {
  if (!win)
    return;

  float dur = (duration > 0) ? (float)duration * 0.016f : 0.3f;
  if (dur < 0.1f) dur = 0.1f;
  if (dur > 1.0f) dur = 1.0f;

  win->is_animating = 1;
  win->anim_mode = 0;

  extern void winmgr_init_mesh(window_t *win);
  winmgr_init_mesh(win);

  anim_start(&win->anim_x, (float)win->x, (float)dest_x, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_y, (float)win->y, (float)dest_y, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_w, (float)win->width, 32.0f, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_h, (float)win->height, 32.0f, dur, EASE_OUT_QUAD);
}

void animation_start_window_minimize(Window *win, int dest_x, int dest_y, int duration) {
  if (!win)
    return;

  float dur = (duration > 0) ? (float)duration * 0.016f : 0.3f;
  if (dur < 0.1f) dur = 0.1f;
  if (dur > 1.0f) dur = 1.0f;

  win->is_animating = 1;
  win->anim_mode = 2; // Minimize mode

  extern void winmgr_init_mesh(window_t *win);
  winmgr_init_mesh(win);

  anim_start(&win->anim_x, (float)win->x, (float)dest_x, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_y, (float)win->y, (float)dest_y, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_w, (float)win->width, 32.0f, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_h, (float)win->height, 32.0f, dur, EASE_OUT_QUAD);
}

void animation_start_window_restore(Window *win, int start_x, int start_y, int duration) {
  if (!win)
    return;

  float dur = (duration > 0) ? (float)duration * 0.016f : 0.3f;
  if (dur < 0.1f) dur = 0.1f;
  if (dur > 1.0f) dur = 1.0f;

  win->is_animating = 1;
  win->anim_mode = 1; // Open/Restore mode

  extern void winmgr_init_mesh(window_t *win);
  winmgr_init_mesh(win);

  anim_start(&win->anim_x, (float)start_x, (float)win->x, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_y, (float)start_y, (float)win->y, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_w, 32.0f, (float)win->width, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_h, 32.0f, (float)win->height, dur, EASE_OUT_QUAD);
}

void animation_start_bounds_transition(Window *win, int start_x, int start_y,
                                       int start_w, int start_h, int duration) {
  if (!win)
    return;

  float dur = (duration > 0) ? (float)duration * 0.016f : 0.3f;
  if (dur < 0.1f) dur = 0.1f;
  if (dur > 1.0f) dur = 1.0f;

  win->is_animating = 1;
  win->anim_mode = 3; // Bounds/Snap mode

  extern void winmgr_init_mesh(window_t *win);
  winmgr_init_mesh(win);

  anim_start(&win->anim_x, (float)start_x, (float)win->x, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_y, (float)start_y, (float)win->y, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_w, (float)start_w, (float)win->width, dur, EASE_OUT_QUAD);
  anim_start(&win->anim_h, (float)start_h, (float)win->height, dur, EASE_OUT_QUAD);
}

void animation_update(uint32_t current_time) {
  (void)current_time;
  // Unified: Handled directly in winmgr_tick_animations / kernel frame loop
}

int has_active_animations(void) {
  extern window_t windows[];
  extern int window_count;
  for (int i = 0; i < window_count; i++) {
    if (windows[i].id != 0 && (windows[i].is_animating ||
                               windows[i].anim_x.active ||
                               windows[i].anim_y.active ||
                               windows[i].anim_w.active ||
                               windows[i].anim_h.active)) {
      return 1;
    }
  }
  return 0;
}

int is_window_animating(Window *win) {
  if (!win)
    return 0;
  return (win->is_animating || win->anim_x.active || win->anim_y.active ||
          win->anim_w.active || win->anim_h.active);
}
