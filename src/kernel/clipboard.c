#include "clipboard.h"
#include "heap.h"
#include "string.h"


#define CLIPBOARD_LIMIT 1024

static char *clipboard_buffer = 0;
static int clipboard_operation = CLIPBOARD_OP_NONE;
static uint32_t clipboard_phone_handle = 0;
static char clipboard_phone_name[64] = {0};

void clipboard_init() {
  clipboard_buffer = (char *)kmalloc(CLIPBOARD_LIMIT);
  memset(clipboard_buffer, 0, CLIPBOARD_LIMIT);
}

void clipboard_copy(const char *text) {
  if (!text || !clipboard_buffer)
    return;

  // Copy with limit
  strncpy(clipboard_buffer, text, CLIPBOARD_LIMIT - 1);
  clipboard_buffer[CLIPBOARD_LIMIT - 1] = 0;
}

const char *clipboard_paste() { return (const char *)clipboard_buffer; }

void clipboard_set_operation(int op) { clipboard_operation = op; }

int clipboard_get_operation() { return clipboard_operation; }

void clipboard_set_phone_info(uint32_t handle, const char *orig_name) {
  clipboard_phone_handle = handle;
  if (orig_name) {
    strncpy(clipboard_phone_name, orig_name, sizeof(clipboard_phone_name) - 1);
    clipboard_phone_name[sizeof(clipboard_phone_name) - 1] = 0;
  } else {
    clipboard_phone_name[0] = 0;
  }
}

uint32_t clipboard_get_phone_handle(void) {
  return clipboard_phone_handle;
}

const char *clipboard_get_phone_filename(void) {
  return clipboard_phone_name;
}
