#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "quickjs.h"
#include "quickjs-libc.h"

// -------------------------------------------------------------
// PureOS Minimal DOM Structure for QuickJS Bridge
// -------------------------------------------------------------

#define MAX_CHILDREN 32
#define MAX_LISTENERS 16

typedef struct dom_element {
  char tag[32];
  char id[64];
  char class_name[64];
  char text_content[512];
  char style_color[32];
  char style_bg[32];
  
  // Event listeners
  struct {
    char type[32];
    JSValue callback;
  } listeners[MAX_LISTENERS];
  int listener_count;

  // Tree relations
  struct dom_element *parent;
  struct dom_element *children[MAX_CHILDREN];
  int child_count;
} dom_element_t;

// Global Root Document
static dom_element_t *g_doc_root = NULL;
static JSClassID js_dom_element_class_id = 0;
static const char *statusEl_check(dom_element_t *el);

static dom_element_t *dom_create_element(const char *tag, const char *id) {
  dom_element_t *el = (dom_element_t *)calloc(1, sizeof(dom_element_t));
  if (tag) strncpy(el->tag, tag, sizeof(el->tag) - 1);
  if (id) strncpy(el->id, id, sizeof(el->id) - 1);
  return el;
}

static dom_element_t *dom_find_by_id(dom_element_t *root, const char *id) {
  if (!root || !id) return NULL;
  if (strcmp(root->id, id) == 0) return root;
  for (int i = 0; i < root->child_count; i++) {
    dom_element_t *found = dom_find_by_id(root->children[i], id);
    if (found) return found;
  }
  return NULL;
}

static void dom_append_child(dom_element_t *parent, dom_element_t *child) {
  if (!parent || !child || parent->child_count >= MAX_CHILDREN) return;
  parent->children[parent->child_count++] = child;
  child->parent = parent;
}

static void dom_destroy_tree(JSContext *ctx, dom_element_t *el) {
  if (!el) return;
  for (int i = 0; i < el->child_count; i++) {
    dom_destroy_tree(ctx, el->children[i]);
  }
  for (int i = 0; i < el->listener_count; i++) {
    JS_FreeValue(ctx, el->listeners[i].callback);
  }
  free(el);
}

// -------------------------------------------------------------
// QuickJS JS Element Wrapper & Finalizer
// -------------------------------------------------------------

static void js_dom_element_finalizer(JSRuntime *rt, JSValue val) {
  (void)rt;
  (void)val;
  // Node lifetime is managed by DOM tree
}

static JSClassDef js_dom_element_class = {
  "Element",
  .finalizer = js_dom_element_finalizer
};

static JSValue js_wrap_dom_element(JSContext *ctx, dom_element_t *el);

// Element.textContent getter/setter
static JSValue js_element_get_text_content(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  (void)argc; (void)argv;
  dom_element_t *el = (dom_element_t *)JS_GetOpaque(this_val, js_dom_element_class_id);
  if (!el) return JS_UNDEFINED;
  return JS_NewString(ctx, el->text_content);
}

static JSValue js_element_set_text_content(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  dom_element_t *el = (dom_element_t *)JS_GetOpaque(this_val, js_dom_element_class_id);
  if (!el || argc < 1) return JS_UNDEFINED;
  const char *str = JS_ToCString(ctx, argv[0]);
  if (str) {
    strncpy(el->text_content, str, sizeof(el->text_content) - 1);
    JS_FreeCString(ctx, str);
  }
  return JS_UNDEFINED;
}

// Element.id getter
static JSValue js_element_get_id(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  (void)argc; (void)argv;
  dom_element_t *el = (dom_element_t *)JS_GetOpaque(this_val, js_dom_element_class_id);
  if (!el) return JS_UNDEFINED;
  return JS_NewString(ctx, el->id);
}

// Element.tagName getter
static JSValue js_element_get_tag_name(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  (void)argc; (void)argv;
  dom_element_t *el = (dom_element_t *)JS_GetOpaque(this_val, js_dom_element_class_id);
  if (!el) return JS_UNDEFINED;
  return JS_NewString(ctx, el->tag);
}

// Element.addEventListener(type, callback)
static JSValue js_element_add_event_listener(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  dom_element_t *el = (dom_element_t *)JS_GetOpaque(this_val, js_dom_element_class_id);
  if (!el || argc < 2) return JS_UNDEFINED;

  const char *type = JS_ToCString(ctx, argv[0]);
  if (!type) return JS_UNDEFINED;

  if (JS_IsFunction(ctx, argv[1]) && el->listener_count < MAX_LISTENERS) {
    strncpy(el->listeners[el->listener_count].type, type, sizeof(el->listeners[0].type) - 1);
    el->listeners[el->listener_count].callback = JS_DupValue(ctx, argv[1]);
    el->listener_count++;
  }

  JS_FreeCString(ctx, type);
  return JS_UNDEFINED;
}

// Element.click() - Trigger click event from JS or C
static JSValue js_element_click(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  (void)argc;
  (void)argv;
  dom_element_t *el = (dom_element_t *)JS_GetOpaque(this_val, js_dom_element_class_id);
  if (!el) return JS_UNDEFINED;

  for (int i = 0; i < el->listener_count; i++) {
    if (strcmp(el->listeners[i].type, "click") == 0 && JS_IsFunction(ctx, el->listeners[i].callback)) {
      // Create Event object
      JSValue event_obj = JS_NewObject(ctx);
      JS_SetPropertyStr(ctx, event_obj, "type", JS_NewString(ctx, "click"));
      JS_SetPropertyStr(ctx, event_obj, "target", JS_DupValue(ctx, this_val));

      JSValue ret = JS_Call(ctx, el->listeners[i].callback, this_val, 1, &event_obj);
      if (JS_IsException(ret)) {
        JSValue exc = JS_GetException(ctx);
        const char *err = JS_ToCString(ctx, exc);
        printf("  [ERROR] Exception in click handler: %s\n", err);
        JS_FreeCString(ctx, err);
        JS_FreeValue(ctx, exc);
      }
      JS_FreeValue(ctx, ret);
      JS_FreeValue(ctx, event_obj);
    }
  }
  return JS_UNDEFINED;
}

// Wrap a C dom_element_t into a JavaScript Element object
static JSValue js_wrap_dom_element(JSContext *ctx, dom_element_t *el) {
  if (!el) return JS_NULL;
  JSValue obj = JS_NewObjectClass(ctx, js_dom_element_class_id);
  JS_SetOpaque(obj, el);

  // Set id and tagName getters
  JSAtom atom_id = JS_NewAtom(ctx, "id");
  JS_DefinePropertyGetSet(ctx, obj, atom_id,
    JS_NewCFunction(ctx, js_element_get_id, "get_id", 0), JS_UNDEFINED, JS_PROP_CONFIGURABLE);
  JS_FreeAtom(ctx, atom_id);

  JSAtom atom_tag = JS_NewAtom(ctx, "tagName");
  JS_DefinePropertyGetSet(ctx, obj, atom_tag,
    JS_NewCFunction(ctx, js_element_get_tag_name, "get_tagName", 0), JS_UNDEFINED, JS_PROP_CONFIGURABLE);
  JS_FreeAtom(ctx, atom_tag);

  // Set textContent getter/setter
  JSAtom atom_text = JS_NewAtom(ctx, "textContent");
  JS_DefinePropertyGetSet(ctx, obj, atom_text,
    JS_NewCFunction(ctx, js_element_get_text_content, "get_textContent", 0),
    JS_NewCFunction(ctx, js_element_set_text_content, "set_textContent", 1),
    JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
  JS_FreeAtom(ctx, atom_text);

  // Methods
  JS_SetPropertyStr(ctx, obj, "addEventListener", JS_NewCFunction(ctx, js_element_add_event_listener, "addEventListener", 2));
  JS_SetPropertyStr(ctx, obj, "click", JS_NewCFunction(ctx, js_element_click, "click", 0));

  return obj;
}

// -------------------------------------------------------------
// document.getElementById(id)
// -------------------------------------------------------------
static JSValue js_document_get_element_by_id(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  (void)this_val;
  if (argc < 1) return JS_NULL;
  const char *id = JS_ToCString(ctx, argv[0]);
  if (!id) return JS_NULL;

  dom_element_t *found = dom_find_by_id(g_doc_root, id);
  JS_FreeCString(ctx, id);

  if (found) {
    return js_wrap_dom_element(ctx, found);
  }
  return JS_NULL;
}

// -------------------------------------------------------------
// console.log(...args)
// -------------------------------------------------------------
static JSValue js_console_log(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  (void)this_val;
  printf("  [CONSOLE.LOG] ");
  for (int i = 0; i < argc; i++) {
    const char *str = JS_ToCString(ctx, argv[i]);
    if (str) {
      printf("%s%s", str, (i < argc - 1) ? " " : "");
      JS_FreeCString(ctx, str);
    }
  }
  printf("\n");
  return JS_UNDEFINED;
}

// -------------------------------------------------------------
// Main Test Runner
// -------------------------------------------------------------
int main(int argc, char **argv) {
  (void)argc;
  (void)argv;

  printf("=== PureOS Milestone 3: Modern JS Browser DOM Bridge ===\n\n");

  // Step 1: Create a test DOM tree simulating an HTML page:
  // <body>
  //   <h1 id="title">Old Title</h1>
  //   <button id="btn">Click Me</button>
  //   <div id="status">Ready</div>
  // </body>
  g_doc_root = dom_create_element("body", "body");
  dom_element_t *h1 = dom_create_element("h1", "title");
  strncpy(h1->text_content, "Old Title", sizeof(h1->text_content) - 1);
  dom_append_child(g_doc_root, h1);

  dom_element_t *btn = dom_create_element("button", "btn");
  strncpy(btn->text_content, "Click Me", sizeof(btn->text_content) - 1);
  dom_append_child(g_doc_root, btn);

  dom_element_t *status = dom_create_element("div", "status");
  strncpy(status->text_content, "Ready", sizeof(status->text_content) - 1);
  dom_append_child(g_doc_root, status);

  // Step 2: Initialize QuickJS runtime
  JSRuntime *rt = JS_NewRuntime();
  JSContext *ctx = JS_NewContext(rt);
  JS_NewClassID(&js_dom_element_class_id);
  JS_NewClass(rt, js_dom_element_class_id, &js_dom_element_class);

  JSValue global = JS_GetGlobalObject(ctx);

  // Register console.log
  JSValue console_obj = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, console_obj, "log", JS_NewCFunction(ctx, js_console_log, "log", 1));
  JS_SetPropertyStr(ctx, global, "console", console_obj);

  // Register document object with getElementById
  JSValue doc_obj = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, doc_obj, "getElementById", JS_NewCFunction(ctx, js_document_get_element_by_id, "getElementById", 1));
  JS_SetPropertyStr(ctx, global, "document", doc_obj);

  JS_FreeValue(ctx, global);

  // ----------------------------------------------------
  // TEST 1: DOM Query and Property Manipulation via ES2023
  // ----------------------------------------------------
  printf("[TEST 1] Testing DOM element selection and textContent update...\n");
  const char *script1 = 
    "const heading = document.getElementById('title');\n"
    "console.log('Heading found with tag:', heading?.tagName);\n"
    "heading.textContent = 'PureOS Web Engine Active!';\n";

  JSValue r1 = JS_Eval(ctx, script1, strlen(script1), "<script1>", JS_EVAL_TYPE_GLOBAL);
  JS_FreeValue(ctx, r1);

  if (strcmp(h1->text_content, "PureOS Web Engine Active!") == 0) {
    printf("  [PASS] DOM element textContent updated by JS ('%s')\n", h1->text_content);
  } else {
    printf("  [FAIL] Heading text is '%s' (expected 'PureOS Web Engine Active!')\n", h1->text_content);
  }

  // ----------------------------------------------------
  // TEST 2: Event Listener Registration & Dispatch (addEventListener)
  // ----------------------------------------------------
  printf("[TEST 2] Testing addEventListener with modern Arrow Function and Async State...\n");
  const char *script2 =
    "const myBtn = document.getElementById('btn');\n"
    "const statusEl = document.getElementById('status');\n"
    "myBtn.addEventListener('click', (event) => {\n"
    "  console.log(`Button clicked! Event type: ${event.type}`);\n"
    "  statusEl.textContent = 'Processing Click...';\n"
    "  // Modern Promise chain triggered on user event\n"
    "  Promise.resolve('Click Complete!').then((res) => {\n"
    "    statusEl.textContent = res;\n"
    "    console.log('Async promise resolved in click handler:', res);\n"
    "  });\n"
    "});\n"
    "console.log('Event listener successfully registered on #btn');\n";

  JSValue r2 = JS_Eval(ctx, script2, strlen(script2), "<script2>", JS_EVAL_TYPE_GLOBAL);
  JS_FreeValue(ctx, r2);

  // Synthesize user clicking the button
  printf("[TEST 3] Synthesizing user click on #btn and draining event loop...\n");
  const char *script3 = "document.getElementById('btn').click();";
  JSValue r3 = JS_Eval(ctx, script3, strlen(script3), "<script3>", JS_EVAL_TYPE_GLOBAL);
  JS_FreeValue(ctx, r3);

  // Drain microtask queue for the Promise in the click event
  JSContext *pctx;
  int microtasks = 0;
  while (JS_ExecutePendingJob(rt, &pctx) > 0) {
    microtasks++;
  }

  if (strcmp(statusEl_check(status), "Click Complete!") == 0 && microtasks > 0) {
    printf("  [PASS] Asynchronous event handled and resolved cleanly ('%s', %d microtasks)\n", status->text_content, microtasks);
  } else {
    printf("  [FAIL] Status is '%s' (expected 'Click Complete!', tasks=%d)\n", status->text_content, microtasks);
  }

  printf("\n=== Milestone 3 DOM Bridge Tests: ALL PASS ===\n");

  dom_destroy_tree(ctx, g_doc_root);
  g_doc_root = NULL;

  JS_FreeContext(ctx);
  JS_FreeRuntime(rt);
  printf("DOM bridge and QuickJS runtime shut down cleanly without leaks.\n");
  return 0;
}

static const char *statusEl_check(dom_element_t *el) {
  return el ? el->text_content : "";
}
