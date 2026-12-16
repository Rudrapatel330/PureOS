#ifndef PUREPOINT_H
#define PUREPOINT_H

#include <stdint.h>

#define PUREPOINT_MAX_SLIDES 32
#define PUREPOINT_MAX_ELEMS  16
#define PUREPOINT_TEXT_MAX   256

typedef enum {
    ELEM_TITLE = 0,
    ELEM_SUBTITLE,
    ELEM_BULLET,
    ELEM_RECT,
    ELEM_CIRCLE,
    ELEM_CARD
} ppt_elem_type_t;

typedef struct {
    ppt_elem_type_t type;
    int x;          // Percentage or normalized coordinate on 16:9 canvas (0-1000)
    int y;          // (0-1000)
    int w;          // (0-1000)
    int h;          // (0-1000)
    char text[PUREPOINT_TEXT_MAX];
    uint32_t fg_color;
    uint32_t bg_color;
    int font_size;  // 0=regular, 1=subtitle/medium, 2=title/large
    int is_bold;
} ppt_element_t;

typedef struct {
    uint32_t bg_color;
    uint32_t bg_gradient_bottom;
    ppt_element_t elements[PUREPOINT_MAX_ELEMS];
    int elem_count;
    char img_file[32];
    char thumb_file[32];
    int has_image;
} ppt_slide_t;

typedef struct {
    ppt_slide_t slides[PUREPOINT_MAX_SLIDES];
    int slide_count;
    int active_slide;
    int selected_elem;     // -1 = none
    int is_editing_text;   // 1 = cursor active in selected_elem text
    int cursor_pos;        // Character offset in text
    int is_presenting;     // 1 = Fullscreen F5 Presentation mode
    int is_dragging;       // Mouse drag in progress
    int drag_start_x;
    int drag_start_y;
    int orig_elem_x;
    int orig_elem_y;
    char filename[64];
    int dialog_mode;       // 0=none, 1=save, 2=open
    int cursor_blink;
    int sidebar_scroll;    // Vertical scroll offset for thumbnail sidebar
} ppt_presentation_t;

void purepoint_init(void);
void purepoint_open(const char *path);

#endif /* PUREPOINT_H */
