// ============================================================================
// js.c - QuickJS ES2023 Modern JavaScript Engine Bridge for PureBrowser
// ============================================================================

#include "js.h"
#include <math.h>
#ifndef NAN
#define NAN (__builtin_nan(""))
#endif
#include "../../lib/quickjs/quickjs.h"
#include "../../kernel/mm/heap.h"
#include "../../kernel/string.h"
#include <time.h>
#include <stdint.h>
#include <stddef.h>
#include "../../lib/tinyexpr.h"

static JSRuntime *g_rt = NULL;
static JSContext *g_ctx = NULL;

extern void print_serial(const char *);
extern void kernel_poll_events(void);
extern uint64_t get_timer_ms_hires(void);
extern void k_itoa_hex(uint32_t val, char *str);

extern int layout_dirty;

// Compatibility stubs
void abort(void) {
    print_serial("FATAL: JS engine called abort()!\n");
    while (1) { kernel_poll_events(); }
}

time_t mktime(struct tm *tp) {
    (void)tp;
    return 0;
}

double difftime(time_t time1, time_t time0) {
    return (double)(time1 - time0);
}

// ----------------------------------------------------------------------------
// C Bridge to litehtml DOM (from browser_container.cpp)
// ----------------------------------------------------------------------------
extern void* jsbridge_get_element_by_id(const char* id);
extern const char* jsbridge_get_tag_name(void* node);
extern const char* jsbridge_get_text_content(void* node);
extern void jsbridge_set_text_content(void* node, const char* text);
extern void jsbridge_add_class(void* node, const char* cls);
extern void jsbridge_remove_class(void* node, const char* cls);
extern int jsbridge_has_class(void* node, const char* cls);
extern void jsbridge_toggle_class(void* node, const char* cls);
extern void jsbridge_set_inner_html(void* node, const char* html);
extern void* jsbridge_query_selector(void* node, const char* selector);
extern int jsbridge_query_selector_all(void* node, const char* selector, void*** out_results);
extern void* jsbridge_retain_node(void* raw_ptr);
extern void jsbridge_release_node(void* handle);
extern const char* jsbridge_get_attribute(void* node, const char* name);
extern void jsbridge_set_attribute(void* node, const char* name, const char* val);
extern const char* jsbridge_get_dataset_attr(void* node, const char* key);
extern const char* jsbridge_get_style_property(void* node, const char* prop);
extern void jsbridge_set_style_property(void* node, const char* prop, const char* val);
extern void* jsbridge_get_document_element(void);
extern void* jsbridge_get_body(void);
extern void* jsbridge_get_parent(void* node);
extern int jsbridge_get_children(void* node, void*** out_children);
extern void* jsbridge_closest(void* node, const char* selector);
extern int jsbridge_contains(void* parent_node, void* child_node);
extern void* jsbridge_create_element(const char* tag_name);
extern void jsbridge_append_child(void* parent_node, void* child_node);
extern void jsbridge_remove_child(void* parent_node, void* child_node);
extern void jsbridge_remove_element(void* node);
extern void jsbridge_get_bounding_client_rect(void* node, int* x, int* y, int* w, int* h);
extern int jsbridge_get_viewport_width(void);
extern int jsbridge_get_viewport_height(void);

// ----------------------------------------------------------------------------
// DOM Node QuickJS Wrapper & Class Definition
// ----------------------------------------------------------------------------
typedef struct {
    void *raw_node;
    void *handle;
} dom_wrapper_t;

static JSClassID g_dom_class_id = 0;

static void js_dom_finalizer(JSRuntime *rt, JSValue val) {
    (void)rt;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque(val, g_dom_class_id);
    if (w) {
        if (w->handle) {
            jsbridge_release_node(w->handle);
        }
        kfree(w);
    }
}

static JSClassDef js_dom_class_def = {
    "Element",
    .finalizer = js_dom_finalizer,
};

static JSValue js_wrap_dom_node(JSContext *ctx, void *node);

// Property: element.tagName
static JSValue js_elem_get_tag_name(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_UNDEFINED;
    return JS_NewString(ctx, jsbridge_get_tag_name(w->raw_node));
}

// Property: element.textContent
static JSValue js_elem_get_text_content(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_UNDEFINED;
    return JS_NewString(ctx, jsbridge_get_text_content(w->raw_node));
}

static JSValue js_elem_set_text_content(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node || argc < 1) return JS_UNDEFINED;
    const char *str = JS_ToCString(ctx, argv[0]);
    if (str) {
        jsbridge_set_text_content(w->raw_node, str);
        JS_FreeCString(ctx, str);
        layout_dirty = 1;
    }
    return JS_UNDEFINED;
}

// Property: element.innerHTML
static JSValue js_elem_get_inner_html(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_UNDEFINED;
    return JS_NewString(ctx, jsbridge_get_text_content(w->raw_node));
}

static JSValue js_elem_set_inner_html(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node || argc < 1) return JS_UNDEFINED;
    const char *str = JS_ToCString(ctx, argv[0]);
    if (str) {
        jsbridge_set_inner_html(w->raw_node, str);
        JS_FreeCString(ctx, str);
        layout_dirty = 1;
    }
    return JS_UNDEFINED;
}

// ----------------------------------------------------------------------------
// Event Listeners Registry
// ----------------------------------------------------------------------------
#define MAX_EVENT_LISTENERS 128

typedef struct {
    void *node;
    char type[32];
    JSValue callback;
} js_event_listener_t;

static js_event_listener_t g_event_listeners[MAX_EVENT_LISTENERS];
static int g_event_listener_count = 0;

static JSValue js_elem_add_event_listener(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 2) return JS_UNDEFINED;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    void *node = w ? w->raw_node : NULL;

    const char *type = JS_ToCString(ctx, argv[0]);
    if (!type) return JS_UNDEFINED;

    if (JS_IsFunction(ctx, argv[1]) && g_event_listener_count < MAX_EVENT_LISTENERS) {
        g_event_listeners[g_event_listener_count].node = node;
        strncpy(g_event_listeners[g_event_listener_count].type, type, 31);
        g_event_listeners[g_event_listener_count].type[31] = 0;
        g_event_listeners[g_event_listener_count].callback = JS_DupValue(ctx, argv[1]);
        g_event_listener_count++;

        char pbuf[32];
        k_itoa_hex((uint32_t)(uintptr_t)node, pbuf);
        print_serial("JS: Registered listener on node 0x");
        print_serial(pbuf);
        print_serial(" type='");
        print_serial(type);
        print_serial("'\n");
    }
    JS_FreeCString(ctx, type);
    return JS_UNDEFINED;
}

static JSValue js_elem_remove_event_listener(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    void *node = w ? w->raw_node : NULL;

    const char *type = JS_ToCString(ctx, argv[0]);
    if (!type) return JS_UNDEFINED;

    for (int i = 0; i < g_event_listener_count; i++) {
        if (g_event_listeners[i].node == node && strcmp(g_event_listeners[i].type, type) == 0) {
            JS_FreeValue(ctx, g_event_listeners[i].callback);
            g_event_listeners[i] = g_event_listeners[g_event_listener_count - 1];
            g_event_listener_count--;
            break;
        }
    }
    JS_FreeCString(ctx, type);
    return JS_UNDEFINED;
}

static JSValue js_elem_get_event_prop(JSContext *ctx, JSValueConst this_val, const char *prop) {
    return JS_GetPropertyStr(ctx, this_val, prop);
}

static JSValue js_elem_set_event_prop(JSContext *ctx, JSValueConst this_val, const char *prop, const char *ev_type, JSValueConst val) {
    JS_SetPropertyStr(ctx, this_val, prop, JS_DupValue(ctx, val));
    if (JS_IsFunction(ctx, val)) {
        JSValue args[2] = { JS_NewString(ctx, ev_type), val };
        js_elem_add_event_listener(ctx, this_val, 2, args);
        JS_FreeValue(ctx, args[0]);
    }
    return JS_UNDEFINED;
}

#define DEF_ELEM_EVENT_PROP(name, ev_type) \
static JSValue js_elem_get_##name(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { \
    (void)argc; (void)argv; \
    return js_elem_get_event_prop(ctx, this_val, "__" #name); \
} \
static JSValue js_elem_set_##name(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { \
    if (argc < 1) return JS_UNDEFINED; \
    return js_elem_set_event_prop(ctx, this_val, "__" #name, ev_type, argv[0]); \
}

DEF_ELEM_EVENT_PROP(onclick, "click")
DEF_ELEM_EVENT_PROP(onkeydown, "keydown")
DEF_ELEM_EVENT_PROP(onkeyup, "keyup")
DEF_ELEM_EVENT_PROP(onchange, "change")
DEF_ELEM_EVENT_PROP(oninput, "input")

// ----------------------------------------------------------------------------
// classList Support
// ----------------------------------------------------------------------------
static JSValue js_classlist_contains(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_FALSE;
    JSValue parent_elem = JS_GetPropertyStr(ctx, this_val, "__elem");
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, parent_elem, g_dom_class_id);
    JS_FreeValue(ctx, parent_elem);
    if (!w || !w->raw_node) return JS_FALSE;

    const char *cls = JS_ToCString(ctx, argv[0]);
    if (!cls) return JS_FALSE;
    int res = jsbridge_has_class(w->raw_node, cls);
    JS_FreeCString(ctx, cls);
    return JS_NewBool(ctx, res);
}

static JSValue js_classlist_add(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    JSValue parent_elem = JS_GetPropertyStr(ctx, this_val, "__elem");
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, parent_elem, g_dom_class_id);
    JS_FreeValue(ctx, parent_elem);
    if (!w || !w->raw_node) return JS_UNDEFINED;

    const char *cls = JS_ToCString(ctx, argv[0]);
    if (cls) {
        jsbridge_add_class(w->raw_node, cls);
        JS_FreeCString(ctx, cls);
        layout_dirty = 1;
    }
    return JS_UNDEFINED;
}

static JSValue js_classlist_remove(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    JSValue parent_elem = JS_GetPropertyStr(ctx, this_val, "__elem");
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, parent_elem, g_dom_class_id);
    JS_FreeValue(ctx, parent_elem);
    if (!w || !w->raw_node) return JS_UNDEFINED;

    const char *cls = JS_ToCString(ctx, argv[0]);
    if (cls) {
        jsbridge_remove_class(w->raw_node, cls);
        JS_FreeCString(ctx, cls);
        layout_dirty = 1;
    }
    return JS_UNDEFINED;
}

static JSValue js_classlist_toggle(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    JSValue parent_elem = JS_GetPropertyStr(ctx, this_val, "__elem");
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, parent_elem, g_dom_class_id);
    JS_FreeValue(ctx, parent_elem);
    if (!w || !w->raw_node) return JS_UNDEFINED;

    const char *cls = JS_ToCString(ctx, argv[0]);
    if (cls) {
        jsbridge_toggle_class(w->raw_node, cls);
        JS_FreeCString(ctx, cls);
        layout_dirty = 1;
    }
    return JS_UNDEFINED;
}

// ----------------------------------------------------------------------------
// Element querySelector / querySelectorAll
// ----------------------------------------------------------------------------
static JSValue js_elem_query_selector(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_NULL;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    void *context_node = w ? w->raw_node : NULL;

    const char *selector = JS_ToCString(ctx, argv[0]);
    if (!selector) return JS_NULL;

    void *found = jsbridge_query_selector(context_node, selector);
    JS_FreeCString(ctx, selector);

    if (found) return js_wrap_dom_node(ctx, found);
    return JS_NULL;
}

static JSValue js_elem_query_selector_all(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_NewArray(ctx);
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    void *context_node = w ? w->raw_node : NULL;

    const char *selector = JS_ToCString(ctx, argv[0]);
    if (!selector) return JS_NewArray(ctx);

    void **results = NULL;
    int count = jsbridge_query_selector_all(context_node, selector, &results);
    JS_FreeCString(ctx, selector);

    JSValue arr = JS_NewArray(ctx);
    for (int i = 0; i < count; i++) {
        JSValue item = js_wrap_dom_node(ctx, results[i]);
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, item);
    }
    return arr;
}

static JSValue js_elem_get_attribute(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_NULL;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_NULL;
    const char *name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_NULL;
    extern const char* jsbridge_get_attribute(void* node, const char* name);
    const char *res = jsbridge_get_attribute(w->raw_node, name);
    JS_FreeCString(ctx, name);
    if (res && res[0]) return JS_NewString(ctx, res);
    return JS_NULL;
}

static JSValue js_elem_set_attribute(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 2) return JS_UNDEFINED;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_UNDEFINED;
    const char *name = JS_ToCString(ctx, argv[0]);
    const char *val = JS_ToCString(ctx, argv[1]);
    if (name && val) {
        extern void jsbridge_set_attribute(void* node, const char* name, const char* val);
        jsbridge_set_attribute(w->raw_node, name, val);
    }
    if (name) JS_FreeCString(ctx, name);
    if (val) JS_FreeCString(ctx, val);
    return JS_UNDEFINED;
}

static JSValue js_elem_get_dataset(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_NewObject(ctx);
    extern const char* jsbridge_get_dataset_attr(void* node, const char* key);
    JSValue ds = JS_NewObject(ctx);
    const char *keys[] = {
        "accent", "app", "color", "layer", "path", "scale", "slide", "tab", "theme", "type", "wp", "lang", NULL
    };
    for (int i = 0; keys[i]; i++) {
        const char *v = jsbridge_get_dataset_attr(w->raw_node, keys[i]);
        if (v && v[0]) {
            JS_SetPropertyStr(ctx, ds, keys[i], JS_NewString(ctx, v));
        }
    }
    return ds;
}

// Style property getter/setter helper
static JSValue js_style_get_prop_internal(JSContext *ctx, JSValueConst this_val, const char *prop) {
    JSValue parent_elem = JS_GetPropertyStr(ctx, this_val, "__elem");
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, parent_elem, g_dom_class_id);
    JS_FreeValue(ctx, parent_elem);
    if (!w || !w->raw_node) return JS_NewString(ctx, "");
    return JS_NewString(ctx, jsbridge_get_style_property(w->raw_node, prop));
}

static JSValue js_style_set_prop_internal(JSContext *ctx, JSValueConst this_val, const char *prop, JSValueConst val) {
    JSValue parent_elem = JS_GetPropertyStr(ctx, this_val, "__elem");
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, parent_elem, g_dom_class_id);
    JS_FreeValue(ctx, parent_elem);
    if (!w || !w->raw_node) return JS_UNDEFINED;
    const char *str = JS_ToCString(ctx, val);
    if (str) {
        jsbridge_set_style_property(w->raw_node, prop, str);
        JS_FreeCString(ctx, str);
    }
    return JS_UNDEFINED;
}

#define DEF_STYLE_PROP(prop_name, css_name) \
static JSValue js_style_get_##prop_name(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { \
    (void)argc; (void)argv; \
    return js_style_get_prop_internal(ctx, this_val, css_name); \
} \
static JSValue js_style_set_##prop_name(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { \
    if (argc < 1) return JS_UNDEFINED; \
    return js_style_set_prop_internal(ctx, this_val, css_name, argv[0]); \
}

DEF_STYLE_PROP(display, "display")
DEF_STYLE_PROP(opacity, "opacity")
DEF_STYLE_PROP(left, "left")
DEF_STYLE_PROP(top, "top")
DEF_STYLE_PROP(width, "width")
DEF_STYLE_PROP(height, "height")
DEF_STYLE_PROP(transform, "transform")
DEF_STYLE_PROP(zindex, "z-index")
DEF_STYLE_PROP(background, "background")
DEF_STYLE_PROP(backgroundcolor, "background-color")
DEF_STYLE_PROP(color, "color")
DEF_STYLE_PROP(border, "border")
DEF_STYLE_PROP(borderradius, "border-radius")
DEF_STYLE_PROP(padding, "padding")
DEF_STYLE_PROP(margin, "margin")
DEF_STYLE_PROP(margintop, "margin-top")
DEF_STYLE_PROP(marginbottom, "margin-bottom")
DEF_STYLE_PROP(marginleft, "margin-left")
DEF_STYLE_PROP(marginright, "margin-right")
DEF_STYLE_PROP(position, "position")
DEF_STYLE_PROP(right, "right")
DEF_STYLE_PROP(bottom, "bottom")
DEF_STYLE_PROP(fontfamily, "font-family")
DEF_STYLE_PROP(fontsize, "font-size")
DEF_STYLE_PROP(fontweight, "font-weight")
DEF_STYLE_PROP(lineheight, "line-height")
DEF_STYLE_PROP(textalign, "text-align")
DEF_STYLE_PROP(cursor, "cursor")
DEF_STYLE_PROP(visibility, "visibility")
DEF_STYLE_PROP(overflow, "overflow")
DEF_STYLE_PROP(boxshadow, "box-shadow")
DEF_STYLE_PROP(minwidth, "min-width")
DEF_STYLE_PROP(minheight, "min-height")
DEF_STYLE_PROP(maxwidth, "max-width")
DEF_STYLE_PROP(maxheight, "max-height")

static JSValue js_style_get_csstext(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    JSValue parent_elem = JS_GetPropertyStr(ctx, this_val, "__elem");
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, parent_elem, g_dom_class_id);
    JS_FreeValue(ctx, parent_elem);
    if (!w || !w->raw_node) return JS_NewString(ctx, "");
    return JS_NewString(ctx, jsbridge_get_attribute(w->raw_node, "style"));
}

static JSValue js_style_set_csstext(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    JSValue parent_elem = JS_GetPropertyStr(ctx, this_val, "__elem");
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, parent_elem, g_dom_class_id);
    JS_FreeValue(ctx, parent_elem);
    if (!w || !w->raw_node) return JS_UNDEFINED;
    const char *str = JS_ToCString(ctx, argv[0]);
    if (str) {
        jsbridge_set_attribute(w->raw_node, "style", str);
        JS_FreeCString(ctx, str);
        layout_dirty = 1;
    }
    return JS_UNDEFINED;
}

static JSValue js_style_set_property(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 2) return JS_UNDEFINED;
    JSValue parent_elem = JS_GetPropertyStr(ctx, this_val, "__elem");
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, parent_elem, g_dom_class_id);
    JS_FreeValue(ctx, parent_elem);
    if (!w || !w->raw_node) return JS_UNDEFINED;
    const char *prop = JS_ToCString(ctx, argv[0]);
    const char *val = JS_ToCString(ctx, argv[1]);
    if (prop && val) {
        jsbridge_set_style_property(w->raw_node, prop, val);
    }
    if (prop) JS_FreeCString(ctx, prop);
    if (val) JS_FreeCString(ctx, val);
    return JS_UNDEFINED;
}

static JSValue js_style_get_property_value(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_NewString(ctx, "");
    const char *prop = JS_ToCString(ctx, argv[0]);
    if (!prop) return JS_NewString(ctx, "");
    JSValue res = js_style_get_prop_internal(ctx, this_val, prop);
    JS_FreeCString(ctx, prop);
    return res;
}

// ----------------------------------------------------------------------------
// Element DOM Properties & Hierarchy
// ----------------------------------------------------------------------------
static JSValue js_elem_get_id(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_NewString(ctx, "");
    return JS_NewString(ctx, jsbridge_get_attribute(w->raw_node, "id"));
}

static JSValue js_elem_set_id(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_UNDEFINED;
    const char *str = JS_ToCString(ctx, argv[0]);
    if (str) {
        jsbridge_set_attribute(w->raw_node, "id", str);
        JS_FreeCString(ctx, str);
    }
    return JS_UNDEFINED;
}

static JSValue js_elem_get_class_name(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_NewString(ctx, "");
    return JS_NewString(ctx, jsbridge_get_attribute(w->raw_node, "class"));
}

static JSValue js_elem_set_class_name(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_UNDEFINED;
    const char *str = JS_ToCString(ctx, argv[0]);
    if (str) {
        jsbridge_set_attribute(w->raw_node, "class", str);
        JS_FreeCString(ctx, str);
        layout_dirty = 1;
    }
    return JS_UNDEFINED;
}

static JSValue js_elem_get_value(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_NewString(ctx, "");
    return JS_NewString(ctx, jsbridge_get_attribute(w->raw_node, "value"));
}

static JSValue js_elem_set_value(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_UNDEFINED;
    const char *str = JS_ToCString(ctx, argv[0]);
    if (str) {
        jsbridge_set_attribute(w->raw_node, "value", str);
        JS_FreeCString(ctx, str);
    }
    return JS_UNDEFINED;
}

static JSValue js_elem_get_parent_element(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_NULL;
    void *p = jsbridge_get_parent(w->raw_node);
    if (p) return js_wrap_dom_node(ctx, p);
    return JS_NULL;
}

static JSValue js_elem_get_children(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_NewArray(ctx);
    void **child_ptrs = NULL;
    int count = jsbridge_get_children(w->raw_node, &child_ptrs);
    JSValue arr = JS_NewArray(ctx);
    for (int i = 0; i < count; i++) {
        JSValue item = js_wrap_dom_node(ctx, child_ptrs[i]);
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, item);
    }
    return arr;
}

static JSValue js_elem_get_client_width(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_NewInt32(ctx, 0);
    int x = 0, y = 0, width = 0, height = 0;
    jsbridge_get_bounding_client_rect(w->raw_node, &x, &y, &width, &height);
    return JS_NewInt32(ctx, width);
}

static JSValue js_elem_get_client_height(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_NewInt32(ctx, 0);
    int x = 0, y = 0, width = 0, height = 0;
    jsbridge_get_bounding_client_rect(w->raw_node, &x, &y, &width, &height);
    return JS_NewInt32(ctx, height);
}

static JSValue js_elem_get_width_attr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    JSValue v = JS_GetPropertyStr(ctx, this_val, "__canvas_w");
    if (!JS_IsUndefined(v)) return v;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_NewInt32(ctx, 300);
    int x = 0, y = 0, width = 0, height = 0;
    jsbridge_get_bounding_client_rect(w->raw_node, &x, &y, &width, &height);
    return JS_NewInt32(ctx, width > 0 ? width : 300);
}

static JSValue js_elem_set_width_attr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    JS_SetPropertyStr(ctx, this_val, "__canvas_w", JS_DupValue(ctx, argv[0]));
    return JS_UNDEFINED;
}

static JSValue js_elem_get_height_attr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    JSValue v = JS_GetPropertyStr(ctx, this_val, "__canvas_h");
    if (!JS_IsUndefined(v)) return v;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_NewInt32(ctx, 150);
    int x = 0, y = 0, width = 0, height = 0;
    jsbridge_get_bounding_client_rect(w->raw_node, &x, &y, &width, &height);
    return JS_NewInt32(ctx, height > 0 ? height : 150);
}

static JSValue js_elem_set_height_attr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    JS_SetPropertyStr(ctx, this_val, "__canvas_h", JS_DupValue(ctx, argv[0]));
    return JS_UNDEFINED;
}

static JSValue js_elem_get_bounding_client_rect(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    int x = 0, y = 0, width = 0, height = 0;
    if (w && w->raw_node) {
        jsbridge_get_bounding_client_rect(w->raw_node, &x, &y, &width, &height);
    }
    JSValue rect = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, rect, "x", JS_NewInt32(ctx, x));
    JS_SetPropertyStr(ctx, rect, "y", JS_NewInt32(ctx, y));
    JS_SetPropertyStr(ctx, rect, "left", JS_NewInt32(ctx, x));
    JS_SetPropertyStr(ctx, rect, "top", JS_NewInt32(ctx, y));
    JS_SetPropertyStr(ctx, rect, "width", JS_NewInt32(ctx, width));
    JS_SetPropertyStr(ctx, rect, "height", JS_NewInt32(ctx, height));
    JS_SetPropertyStr(ctx, rect, "right", JS_NewInt32(ctx, x + width));
    JS_SetPropertyStr(ctx, rect, "bottom", JS_NewInt32(ctx, y + height));
    return rect;
}

static JSValue js_elem_closest(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_NULL;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (!w || !w->raw_node) return JS_NULL;
    const char *sel = JS_ToCString(ctx, argv[0]);
    if (!sel) return JS_NULL;
    void *found = jsbridge_closest(w->raw_node, sel);
    JS_FreeCString(ctx, sel);
    if (found) return js_wrap_dom_node(ctx, found);
    return JS_NULL;
}

static JSValue js_elem_contains(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_FALSE;
    dom_wrapper_t *parent_w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    dom_wrapper_t *child_w = (dom_wrapper_t *)JS_GetOpaque2(ctx, argv[0], g_dom_class_id);
    if (!parent_w || !parent_w->raw_node || !child_w || !child_w->raw_node) return JS_FALSE;
    int res = jsbridge_contains(parent_w->raw_node, child_w->raw_node);
    return JS_NewBool(ctx, res);
}

static JSValue js_elem_append_child(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    dom_wrapper_t *p_w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    dom_wrapper_t *c_w = (dom_wrapper_t *)JS_GetOpaque2(ctx, argv[0], g_dom_class_id);
    if (p_w && p_w->raw_node && c_w && c_w->raw_node) {
        jsbridge_append_child(p_w->raw_node, c_w->raw_node);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_elem_remove_child(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    dom_wrapper_t *p_w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    dom_wrapper_t *c_w = (dom_wrapper_t *)JS_GetOpaque2(ctx, argv[0], g_dom_class_id);
    if (p_w && p_w->raw_node && c_w && c_w->raw_node) {
        jsbridge_remove_child(p_w->raw_node, c_w->raw_node);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_elem_remove(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (w && w->raw_node) {
        jsbridge_remove_element(w->raw_node);
    }
    return JS_UNDEFINED;
}

static JSValue js_elem_click(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    dom_wrapper_t *w = (dom_wrapper_t *)JS_GetOpaque2(ctx, this_val, g_dom_class_id);
    if (w && w->raw_node) {
        js_dispatch_event(w->raw_node, "click", 0, 0);
    }
    return JS_UNDEFINED;
}

static JSValue js_noop(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    return JS_UNDEFINED;
}

// ----------------------------------------------------------------------------
// Canvas 2D Rendering Context
// ----------------------------------------------------------------------------
static JSValue js_canvas_fill_rect(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    layout_dirty = 1;
    return JS_UNDEFINED;
}

static JSValue js_canvas_clear_rect(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    layout_dirty = 1;
    return JS_UNDEFINED;
}

static JSValue js_canvas_get_context(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_NULL;
    const char *type = JS_ToCString(ctx, argv[0]);
    if (!type) return JS_NULL;
    int is_2d = strcmp(type, "2d") == 0;
    JS_FreeCString(ctx, type);
    if (!is_2d) return JS_NULL;

    JSValue existing = JS_GetPropertyStr(ctx, this_val, "__ctx2d");
    if (!JS_IsUndefined(existing)) return existing;

    JSValue ctx2d = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, ctx2d, "canvas", JS_DupValue(ctx, this_val));
    JS_SetPropertyStr(ctx, ctx2d, "fillStyle", JS_NewString(ctx, "#000000"));
    JS_SetPropertyStr(ctx, ctx2d, "strokeStyle", JS_NewString(ctx, "#000000"));
    JS_SetPropertyStr(ctx, ctx2d, "font", JS_NewString(ctx, "10px sans-serif"));
    JS_SetPropertyStr(ctx, ctx2d, "lineWidth", JS_NewInt32(ctx, 1));
    JS_SetPropertyStr(ctx, ctx2d, "fillRect", JS_NewCFunction(ctx, js_canvas_fill_rect, "fillRect", 4));
    JS_SetPropertyStr(ctx, ctx2d, "clearRect", JS_NewCFunction(ctx, js_canvas_clear_rect, "clearRect", 4));
    JS_SetPropertyStr(ctx, ctx2d, "beginPath", JS_NewCFunction(ctx, js_noop, "beginPath", 0));
    JS_SetPropertyStr(ctx, ctx2d, "arc", JS_NewCFunction(ctx, js_noop, "arc", 5));
    JS_SetPropertyStr(ctx, ctx2d, "fill", JS_NewCFunction(ctx, js_noop, "fill", 0));
    JS_SetPropertyStr(ctx, ctx2d, "stroke", JS_NewCFunction(ctx, js_noop, "stroke", 0));
    JS_SetPropertyStr(ctx, ctx2d, "moveTo", JS_NewCFunction(ctx, js_noop, "moveTo", 2));
    JS_SetPropertyStr(ctx, ctx2d, "lineTo", JS_NewCFunction(ctx, js_noop, "lineTo", 2));
    JS_SetPropertyStr(ctx, ctx2d, "fillText", JS_NewCFunction(ctx, js_noop, "fillText", 3));
    JS_SetPropertyStr(ctx, ctx2d, "save", JS_NewCFunction(ctx, js_noop, "save", 0));
    JS_SetPropertyStr(ctx, ctx2d, "restore", JS_NewCFunction(ctx, js_noop, "restore", 0));
    JS_SetPropertyStr(ctx, ctx2d, "translate", JS_NewCFunction(ctx, js_noop, "translate", 2));
    JS_SetPropertyStr(ctx, ctx2d, "scale", JS_NewCFunction(ctx, js_noop, "scale", 2));
    JS_SetPropertyStr(ctx, ctx2d, "rotate", JS_NewCFunction(ctx, js_noop, "rotate", 1));

    JS_SetPropertyStr(ctx, this_val, "__ctx2d", JS_DupValue(ctx, ctx2d));
    return ctx2d;
}

// ----------------------------------------------------------------------------
// Create and wrap a DOM node in QuickJS
// ----------------------------------------------------------------------------
static void js_define_style_prop(JSContext *ctx, JSValue st_obj, const char *name, JSCFunction *get_fn, JSCFunction *set_fn) {
    JSAtom a = JS_NewAtom(ctx, name);
    JS_DefinePropertyGetSet(ctx, st_obj, a,
        JS_NewCFunction(ctx, get_fn, name, 0),
        JS_NewCFunction(ctx, set_fn, name, 1),
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, a);
}

static JSValue js_wrap_dom_node(JSContext *ctx, void *node) {
    if (!node) return JS_NULL;

    dom_wrapper_t *w = (dom_wrapper_t *)kmalloc(sizeof(dom_wrapper_t));
    if (!w) return JS_NULL;
    w->raw_node = node;
    w->handle = jsbridge_retain_node(node);

    JSValue obj = JS_NewObjectClass(ctx, g_dom_class_id);
    JS_SetOpaque(obj, w);

    // Define tagName getter
    JSAtom atom_tag = JS_NewAtom(ctx, "tagName");
    JS_DefinePropertyGetSet(ctx, obj, atom_tag,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_tag_name, "get_tagName", 0),
        JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_tag);

    // Define id getter/setter
    JSAtom atom_id = JS_NewAtom(ctx, "id");
    JS_DefinePropertyGetSet(ctx, obj, atom_id,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_id, "get_id", 0),
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_set_id, "set_id", 1),
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_id);

    // Define className getter/setter
    JSAtom atom_cls = JS_NewAtom(ctx, "className");
    JS_DefinePropertyGetSet(ctx, obj, atom_cls,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_class_name, "get_className", 0),
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_set_class_name, "set_className", 1),
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_cls);

    // Define textContent getter and setter
    JSAtom atom_text = JS_NewAtom(ctx, "textContent");
    JS_DefinePropertyGetSet(ctx, obj, atom_text,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_text_content, "get_textContent", 0),
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_set_text_content, "set_textContent", 1),
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_text);

    // Define innerText alias to textContent
    JSAtom atom_intext = JS_NewAtom(ctx, "innerText");
    JS_DefinePropertyGetSet(ctx, obj, atom_intext,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_text_content, "get_innerText", 0),
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_set_text_content, "set_innerText", 1),
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_intext);

    // Define innerHTML getter and setter
    JSAtom atom_html = JS_NewAtom(ctx, "innerHTML");
    JS_DefinePropertyGetSet(ctx, obj, atom_html,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_inner_html, "get_innerHTML", 0),
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_set_inner_html, "set_innerHTML", 1),
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_html);

    // Define value getter and setter
    JSAtom atom_val = JS_NewAtom(ctx, "value");
    JS_DefinePropertyGetSet(ctx, obj, atom_val,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_value, "get_value", 0),
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_set_value, "set_value", 1),
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_val);

    // Define parentElement and parentNode
    JSAtom atom_pe = JS_NewAtom(ctx, "parentElement");
    JS_DefinePropertyGetSet(ctx, obj, atom_pe,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_parent_element, "get_parentElement", 0),
        JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_pe);

    JSAtom atom_pn = JS_NewAtom(ctx, "parentNode");
    JS_DefinePropertyGetSet(ctx, obj, atom_pn,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_parent_element, "get_parentNode", 0),
        JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_pn);

    // Define children
    JSAtom atom_ch = JS_NewAtom(ctx, "children");
    JS_DefinePropertyGetSet(ctx, obj, atom_ch,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_children, "get_children", 0),
        JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_ch);

    // Define clientWidth and clientHeight
    JSAtom atom_cw = JS_NewAtom(ctx, "clientWidth");
    JS_DefinePropertyGetSet(ctx, obj, atom_cw,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_client_width, "get_clientWidth", 0),
        JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_cw);

    JSAtom atom_ch2 = JS_NewAtom(ctx, "clientHeight");
    JS_DefinePropertyGetSet(ctx, obj, atom_ch2,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_client_height, "get_clientHeight", 0),
        JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_ch2);

    // Define width and height properties
    JSAtom atom_wattr = JS_NewAtom(ctx, "width");
    JS_DefinePropertyGetSet(ctx, obj, atom_wattr,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_width_attr, "get_width", 0),
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_set_width_attr, "set_width", 1),
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_wattr);

    JSAtom atom_hattr = JS_NewAtom(ctx, "height");
    JS_DefinePropertyGetSet(ctx, obj, atom_hattr,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_height_attr, "get_height", 0),
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_set_height_attr, "set_height", 1),
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_hattr);

    // classList object
    JSValue cl_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, cl_obj, "__elem", JS_DupValue(ctx, obj));
    JS_SetPropertyStr(ctx, cl_obj, "contains", JS_NewCFunction(ctx, js_classlist_contains, "contains", 1));
    JS_SetPropertyStr(ctx, cl_obj, "add", JS_NewCFunction(ctx, js_classlist_add, "add", 1));
    JS_SetPropertyStr(ctx, cl_obj, "remove", JS_NewCFunction(ctx, js_classlist_remove, "remove", 1));
    JS_SetPropertyStr(ctx, cl_obj, "toggle", JS_NewCFunction(ctx, js_classlist_toggle, "toggle", 1));
    JS_SetPropertyStr(ctx, obj, "classList", cl_obj);

    // style object
    JSValue st_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, st_obj, "__elem", JS_DupValue(ctx, obj));
    
    js_define_style_prop(ctx, st_obj, "display", (JSCFunction *)js_style_get_display, (JSCFunction *)js_style_set_display);
    js_define_style_prop(ctx, st_obj, "opacity", (JSCFunction *)js_style_get_opacity, (JSCFunction *)js_style_set_opacity);
    js_define_style_prop(ctx, st_obj, "left", (JSCFunction *)js_style_get_left, (JSCFunction *)js_style_set_left);
    js_define_style_prop(ctx, st_obj, "top", (JSCFunction *)js_style_get_top, (JSCFunction *)js_style_set_top);
    js_define_style_prop(ctx, st_obj, "width", (JSCFunction *)js_style_get_width, (JSCFunction *)js_style_set_width);
    js_define_style_prop(ctx, st_obj, "height", (JSCFunction *)js_style_get_height, (JSCFunction *)js_style_set_height);
    js_define_style_prop(ctx, st_obj, "transform", (JSCFunction *)js_style_get_transform, (JSCFunction *)js_style_set_transform);
    js_define_style_prop(ctx, st_obj, "zIndex", (JSCFunction *)js_style_get_zindex, (JSCFunction *)js_style_set_zindex);
    js_define_style_prop(ctx, st_obj, "background", (JSCFunction *)js_style_get_background, (JSCFunction *)js_style_set_background);
    js_define_style_prop(ctx, st_obj, "backgroundColor", (JSCFunction *)js_style_get_backgroundcolor, (JSCFunction *)js_style_set_backgroundcolor);
    js_define_style_prop(ctx, st_obj, "color", (JSCFunction *)js_style_get_color, (JSCFunction *)js_style_set_color);
    js_define_style_prop(ctx, st_obj, "border", (JSCFunction *)js_style_get_border, (JSCFunction *)js_style_set_border);
    js_define_style_prop(ctx, st_obj, "borderRadius", (JSCFunction *)js_style_get_borderradius, (JSCFunction *)js_style_set_borderradius);
    js_define_style_prop(ctx, st_obj, "padding", (JSCFunction *)js_style_get_padding, (JSCFunction *)js_style_set_padding);
    js_define_style_prop(ctx, st_obj, "margin", (JSCFunction *)js_style_get_margin, (JSCFunction *)js_style_set_margin);
    js_define_style_prop(ctx, st_obj, "marginTop", (JSCFunction *)js_style_get_margintop, (JSCFunction *)js_style_set_margintop);
    js_define_style_prop(ctx, st_obj, "marginBottom", (JSCFunction *)js_style_get_marginbottom, (JSCFunction *)js_style_set_marginbottom);
    js_define_style_prop(ctx, st_obj, "marginLeft", (JSCFunction *)js_style_get_marginleft, (JSCFunction *)js_style_set_marginleft);
    js_define_style_prop(ctx, st_obj, "marginRight", (JSCFunction *)js_style_get_marginright, (JSCFunction *)js_style_set_marginright);
    js_define_style_prop(ctx, st_obj, "position", (JSCFunction *)js_style_get_position, (JSCFunction *)js_style_set_position);
    js_define_style_prop(ctx, st_obj, "right", (JSCFunction *)js_style_get_right, (JSCFunction *)js_style_set_right);
    js_define_style_prop(ctx, st_obj, "bottom", (JSCFunction *)js_style_get_bottom, (JSCFunction *)js_style_set_bottom);
    js_define_style_prop(ctx, st_obj, "fontFamily", (JSCFunction *)js_style_get_fontfamily, (JSCFunction *)js_style_set_fontfamily);
    js_define_style_prop(ctx, st_obj, "fontSize", (JSCFunction *)js_style_get_fontsize, (JSCFunction *)js_style_set_fontsize);
    js_define_style_prop(ctx, st_obj, "fontWeight", (JSCFunction *)js_style_get_fontweight, (JSCFunction *)js_style_set_fontweight);
    js_define_style_prop(ctx, st_obj, "lineHeight", (JSCFunction *)js_style_get_lineheight, (JSCFunction *)js_style_set_lineheight);
    js_define_style_prop(ctx, st_obj, "textAlign", (JSCFunction *)js_style_get_textalign, (JSCFunction *)js_style_set_textalign);
    js_define_style_prop(ctx, st_obj, "cursor", (JSCFunction *)js_style_get_cursor, (JSCFunction *)js_style_set_cursor);
    js_define_style_prop(ctx, st_obj, "visibility", (JSCFunction *)js_style_get_visibility, (JSCFunction *)js_style_set_visibility);
    js_define_style_prop(ctx, st_obj, "overflow", (JSCFunction *)js_style_get_overflow, (JSCFunction *)js_style_set_overflow);
    js_define_style_prop(ctx, st_obj, "boxShadow", (JSCFunction *)js_style_get_boxshadow, (JSCFunction *)js_style_set_boxshadow);
    js_define_style_prop(ctx, st_obj, "minWidth", (JSCFunction *)js_style_get_minwidth, (JSCFunction *)js_style_set_minwidth);
    js_define_style_prop(ctx, st_obj, "minHeight", (JSCFunction *)js_style_get_minheight, (JSCFunction *)js_style_set_minheight);
    js_define_style_prop(ctx, st_obj, "maxWidth", (JSCFunction *)js_style_get_maxwidth, (JSCFunction *)js_style_set_maxwidth);
    js_define_style_prop(ctx, st_obj, "maxHeight", (JSCFunction *)js_style_get_maxheight, (JSCFunction *)js_style_set_maxheight);
    js_define_style_prop(ctx, st_obj, "cssText", (JSCFunction *)js_style_get_csstext, (JSCFunction *)js_style_set_csstext);

    JS_SetPropertyStr(ctx, st_obj, "setProperty", JS_NewCFunction(ctx, js_style_set_property, "setProperty", 2));
    JS_SetPropertyStr(ctx, st_obj, "getPropertyValue", JS_NewCFunction(ctx, js_style_get_property_value, "getPropertyValue", 1));

    JS_SetPropertyStr(ctx, obj, "style", st_obj);

    // Define dataset getter
    JSAtom atom_dataset = JS_NewAtom(ctx, "dataset");
    JS_DefinePropertyGetSet(ctx, obj, atom_dataset,
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_dataset, "get_dataset", 0),
        JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(ctx, atom_dataset);

    // DOM Element Methods
    JS_SetPropertyStr(ctx, obj, "addEventListener", JS_NewCFunction(ctx, js_elem_add_event_listener, "addEventListener", 2));
    JS_SetPropertyStr(ctx, obj, "removeEventListener", JS_NewCFunction(ctx, js_elem_remove_event_listener, "removeEventListener", 2));
    JS_SetPropertyStr(ctx, obj, "querySelector", JS_NewCFunction(ctx, js_elem_query_selector, "querySelector", 1));
    JS_SetPropertyStr(ctx, obj, "querySelectorAll", JS_NewCFunction(ctx, js_elem_query_selector_all, "querySelectorAll", 1));
    JS_SetPropertyStr(ctx, obj, "getAttribute", JS_NewCFunction(ctx, js_elem_get_attribute, "getAttribute", 1));
    JS_SetPropertyStr(ctx, obj, "setAttribute", JS_NewCFunction(ctx, js_elem_set_attribute, "setAttribute", 2));
    JS_SetPropertyStr(ctx, obj, "getBoundingClientRect", JS_NewCFunction(ctx, js_elem_get_bounding_client_rect, "getBoundingClientRect", 0));
    JS_SetPropertyStr(ctx, obj, "closest", JS_NewCFunction(ctx, js_elem_closest, "closest", 1));
    JS_SetPropertyStr(ctx, obj, "contains", JS_NewCFunction(ctx, js_elem_contains, "contains", 1));
    JS_SetPropertyStr(ctx, obj, "appendChild", JS_NewCFunction(ctx, js_elem_append_child, "appendChild", 1));
    JS_SetPropertyStr(ctx, obj, "removeChild", JS_NewCFunction(ctx, js_elem_remove_child, "removeChild", 1));
    JS_SetPropertyStr(ctx, obj, "remove", JS_NewCFunction(ctx, js_elem_remove, "remove", 0));
    JS_SetPropertyStr(ctx, obj, "focus", JS_NewCFunction(ctx, js_noop, "focus", 0));
    JS_SetPropertyStr(ctx, obj, "blur", JS_NewCFunction(ctx, js_noop, "blur", 0));
    JS_SetPropertyStr(ctx, obj, "click", JS_NewCFunction(ctx, js_elem_click, "click", 0));
    JS_SetPropertyStr(ctx, obj, "getContext", JS_NewCFunction(ctx, js_canvas_get_context, "getContext", 1));

#define BIND_ELEM_EVENT_PROP(name) do { \
    JSAtom a = JS_NewAtom(ctx, #name); \
    JS_DefinePropertyGetSet(ctx, obj, a, \
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_get_##name, "get_" #name, 0), \
        JS_NewCFunction(ctx, (JSCFunction *)js_elem_set_##name, "set_" #name, 1), \
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE); \
    JS_FreeAtom(ctx, a); \
} while(0)

    BIND_ELEM_EVENT_PROP(onclick);
    BIND_ELEM_EVENT_PROP(onkeydown);
    BIND_ELEM_EVENT_PROP(onkeyup);
    BIND_ELEM_EVENT_PROP(onchange);
    BIND_ELEM_EVENT_PROP(oninput);
#undef BIND_ELEM_EVENT_PROP

    return obj;
}

// ----------------------------------------------------------------------------
// document & window Globals
// ----------------------------------------------------------------------------
static JSValue js_doc_get_element_by_id(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc < 1) return JS_NULL;
    const char *id = JS_ToCString(ctx, argv[0]);
    if (!id) return JS_NULL;
    void *found = jsbridge_get_element_by_id(id);
    JS_FreeCString(ctx, id);
    if (found) return js_wrap_dom_node(ctx, found);
    return JS_NULL;
}

static JSValue js_doc_create_element(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc < 1) return JS_NULL;
    const char *tag = JS_ToCString(ctx, argv[0]);
    if (!tag) return JS_NULL;
    void *node = jsbridge_create_element(tag);
    JS_FreeCString(ctx, tag);
    if (!node) return JS_NULL;
    return js_wrap_dom_node(ctx, node);
}

static JSValue js_doc_get_body(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    void *b = jsbridge_get_body();
    if (b) return js_wrap_dom_node(ctx, b);
    return JS_NULL;
}

static JSValue js_doc_get_document_element(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    void *de = jsbridge_get_document_element();
    if (de) return js_wrap_dom_node(ctx, de);
    return JS_NULL;
}

static JSValue js_console_log(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    print_serial("[JS CONSOLE] ");
    for (int i = 0; i < argc; i++) {
        const char *str = JS_ToCString(ctx, argv[i]);
        if (str) {
            print_serial(str);
            if (i < argc - 1) print_serial(" ");
            JS_FreeCString(ctx, str);
        }
    }
    print_serial("\n");
    return JS_UNDEFINED;
}

static JSValue js_alert(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    print_serial("[JS ALERT] ");
    if (argc > 0) {
        const char *str = JS_ToCString(ctx, argv[0]);
        if (str) {
            print_serial(str);
            JS_FreeCString(ctx, str);
        }
    }
    print_serial("\n");
    return JS_UNDEFINED;
}

// Math.evaluate using TinyExpr
static JSValue js_math_evaluate(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0])) return JS_NAN;
    const char *expr = JS_ToCString(ctx, argv[0]);
    if (!expr) return JS_NAN;

    int error = 0;
    double result = te_interp(expr, &error);
    JS_FreeCString(ctx, expr);

    if (error != 0) return JS_NAN;
    return JS_NewFloat64(ctx, result);
}

// ----------------------------------------------------------------------------
// Timer Support (setTimeout, setInterval, clearTimeout, clearInterval)
// ----------------------------------------------------------------------------
#define MAX_JS_TIMERS 32

typedef struct {
    int id;
    int active;
    int is_interval;
    int delay_ms;
    int remaining_ms;
    JSValue callback;
} js_timer_t;

static js_timer_t g_timers[MAX_JS_TIMERS];
static int g_next_timer_id = 1;

static JSValue js_set_timeout_internal(JSContext *ctx, int argc, JSValueConst *argv, int is_interval) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_NewInt32(ctx, 0);

    int delay = 0;
    if (argc >= 2) {
        int32_t d = 0;
        JS_ToInt32(ctx, &d, argv[1]);
        if (d > 0) delay = d;
    }

    int slot = -1;
    for (int i = 0; i < MAX_JS_TIMERS; i++) {
        if (!g_timers[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return JS_NewInt32(ctx, 0);

    int tid = g_next_timer_id++;
    g_timers[slot].id = tid;
    g_timers[slot].active = 1;
    g_timers[slot].is_interval = is_interval;
    g_timers[slot].delay_ms = delay;
    g_timers[slot].remaining_ms = delay;
    g_timers[slot].callback = JS_DupValue(ctx, argv[0]);

    return JS_NewInt32(ctx, tid);
}

static JSValue js_set_timeout(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    return js_set_timeout_internal(ctx, argc, argv, 0);
}

static JSValue js_set_interval(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    return js_set_timeout_internal(ctx, argc, argv, 1);
}

static JSValue js_clear_timeout(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc < 1) return JS_UNDEFINED;
    int32_t tid = 0;
    JS_ToInt32(ctx, &tid, argv[0]);
    for (int i = 0; i < MAX_JS_TIMERS; i++) {
        if (g_timers[i].active && g_timers[i].id == tid) {
            g_timers[i].active = 0;
            JS_FreeValue(ctx, g_timers[i].callback);
            g_timers[i].callback = JS_UNDEFINED;
            break;
        }
    }
    return JS_UNDEFINED;
}

static JSValue js_get_computed_style(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc >= 1 && JS_IsObject(argv[0])) {
        JSValue st = JS_GetPropertyStr(ctx, argv[0], "style");
        if (!JS_IsUndefined(st)) return st;
    }
    return JS_NewObject(ctx);
}

static JSValue js_win_get_inner_width(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    return JS_NewInt32(ctx, jsbridge_get_viewport_width());
}

static JSValue js_win_get_inner_height(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    return JS_NewInt32(ctx, jsbridge_get_viewport_height());
}

static JSValue js_request_animation_frame(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    return js_set_timeout_internal(ctx, argc, argv, 0);
}

static JSValue js_cancel_animation_frame(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    return js_clear_timeout(ctx, this_val, argc, argv);
}

static JSValue js_win_get_onload(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    return JS_GetPropertyStr(ctx, this_val, "__onload_fn");
}

static JSValue js_win_set_onload(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1) return JS_UNDEFINED;
    JS_SetPropertyStr(ctx, this_val, "__onload_fn", JS_DupValue(ctx, argv[0]));
    if (JS_IsFunction(ctx, argv[0])) {
        JSValue args[2] = { JS_NewString(ctx, "load"), argv[0] };
        js_elem_add_event_listener(ctx, this_val, 2, args);
        JS_FreeValue(ctx, args[0]);
    }
    return JS_UNDEFINED;
}

// In-memory localStorage support
#define MAX_LOCALSTORAGE_ITEMS 64
typedef struct {
    char key[64];
    char val[256];
} localstorage_item_t;
static localstorage_item_t g_localstorage[MAX_LOCALSTORAGE_ITEMS];
static int g_localstorage_count = 0;

static JSValue js_localstorage_get_item(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc < 1) return JS_NULL;
    const char *key = JS_ToCString(ctx, argv[0]);
    if (!key) return JS_NULL;
    for (int i = 0; i < g_localstorage_count; i++) {
        if (strcmp(g_localstorage[i].key, key) == 0) {
            JS_FreeCString(ctx, key);
            return JS_NewString(ctx, g_localstorage[i].val);
        }
    }
    JS_FreeCString(ctx, key);
    return JS_NULL;
}

static JSValue js_localstorage_set_item(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc < 2) return JS_UNDEFINED;
    const char *key = JS_ToCString(ctx, argv[0]);
    const char *val = JS_ToCString(ctx, argv[1]);
    if (key && val) {
        int found = 0;
        for (int i = 0; i < g_localstorage_count; i++) {
            if (strcmp(g_localstorage[i].key, key) == 0) {
                strncpy(g_localstorage[i].val, val, sizeof(g_localstorage[i].val) - 1);
                g_localstorage[i].val[sizeof(g_localstorage[i].val) - 1] = 0;
                found = 1;
                break;
            }
        }
        if (!found && g_localstorage_count < MAX_LOCALSTORAGE_ITEMS) {
            strncpy(g_localstorage[g_localstorage_count].key, key, sizeof(g_localstorage[g_localstorage_count].key) - 1);
            g_localstorage[g_localstorage_count].key[sizeof(g_localstorage[g_localstorage_count].key) - 1] = 0;
            strncpy(g_localstorage[g_localstorage_count].val, val, sizeof(g_localstorage[g_localstorage_count].val) - 1);
            g_localstorage[g_localstorage_count].val[sizeof(g_localstorage[g_localstorage_count].val) - 1] = 0;
            g_localstorage_count++;
        }
    }
    if (key) JS_FreeCString(ctx, key);
    if (val) JS_FreeCString(ctx, val);
    return JS_UNDEFINED;
}

static JSValue js_localstorage_remove_item(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc < 1) return JS_UNDEFINED;
    const char *key = JS_ToCString(ctx, argv[0]);
    if (key) {
        for (int i = 0; i < g_localstorage_count; i++) {
            if (strcmp(g_localstorage[i].key, key) == 0) {
                g_localstorage[i] = g_localstorage[g_localstorage_count - 1];
                g_localstorage_count--;
                break;
            }
        }
        JS_FreeCString(ctx, key);
    }
    return JS_UNDEFINED;
}

static JSValue js_localstorage_clear(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    g_localstorage_count = 0;
    return JS_UNDEFINED;
}

// ----------------------------------------------------------------------------
// Timer Tick (called every frame from browser draw callback)
// ----------------------------------------------------------------------------
void js_tick_timers(void) {
    if (!g_ctx || !g_rt) return;

    for (int i = 0; i < MAX_JS_TIMERS; i++) {
        if (!g_timers[i].active) continue;
        g_timers[i].remaining_ms -= 16;
        if (g_timers[i].remaining_ms <= 0) {
            if (g_timers[i].is_interval) {
                g_timers[i].remaining_ms = g_timers[i].delay_ms;
            } else {
                g_timers[i].active = 0;
            }

            if (JS_IsFunction(g_ctx, g_timers[i].callback)) {
                JSValue ret = JS_Call(g_ctx, g_timers[i].callback, JS_UNDEFINED, 0, NULL);
                if (JS_IsException(ret)) {
                    JSValue exc = JS_GetException(g_ctx);
                    const char *err = JS_ToCString(g_ctx, exc);
                    print_serial("JS TIMER ERROR: ");
                    if (err) { print_serial(err); JS_FreeCString(g_ctx, err); }
                    print_serial("\n");
                    JS_FreeValue(g_ctx, exc);
                }
                JS_FreeValue(g_ctx, ret);
            }

            if (!g_timers[i].active && !g_timers[i].is_interval) {
                JS_FreeValue(g_ctx, g_timers[i].callback);
                g_timers[i].callback = JS_UNDEFINED;
            }
        }
    }

    // Drain pending Promise / async microtasks
    JSContext *pctx;
    while (JS_ExecutePendingJob(g_rt, &pctx) > 0) {}
}

// ----------------------------------------------------------------------------
// Event Dispatch (clicks, mouseover, etc.)
// ----------------------------------------------------------------------------
static JSValue js_event_stop_propagation(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    JS_SetPropertyStr(ctx, this_val, "__stopped", JS_NewBool(ctx, 1));
    return JS_UNDEFINED;
}

static JSValue js_event_prevent_default(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc; (void)argv;
    JS_SetPropertyStr(ctx, this_val, "defaultPrevented", JS_NewBool(ctx, 1));
    return JS_UNDEFINED;
}

int js_dispatch_event(void *node, const char *event_type, int mx, int my) {
    if (!g_ctx || !g_rt || !event_type) return 0;

    int stopped = 0;
    for (int i = 0; i < g_event_listener_count; i++) {
        if (g_event_listeners[i].node == node && strcmp(g_event_listeners[i].type, event_type) == 0) {
            if (!JS_IsFunction(g_ctx, g_event_listeners[i].callback)) continue;

            JSValue event_obj = JS_NewObject(g_ctx);
            JS_SetPropertyStr(g_ctx, event_obj, "type", JS_NewString(g_ctx, event_type));
            JS_SetPropertyStr(g_ctx, event_obj, "clientX", JS_NewInt32(g_ctx, mx));
            JS_SetPropertyStr(g_ctx, event_obj, "clientY", JS_NewInt32(g_ctx, my));
            JS_SetPropertyStr(g_ctx, event_obj, "pageX", JS_NewInt32(g_ctx, mx));
            JS_SetPropertyStr(g_ctx, event_obj, "pageY", JS_NewInt32(g_ctx, my));
            JS_SetPropertyStr(g_ctx, event_obj, "bubbles", JS_NewBool(g_ctx, 1));
            JS_SetPropertyStr(g_ctx, event_obj, "cancelable", JS_NewBool(g_ctx, 1));
            JS_SetPropertyStr(g_ctx, event_obj, "defaultPrevented", JS_NewBool(g_ctx, 0));
            JS_SetPropertyStr(g_ctx, event_obj, "__stopped", JS_NewBool(g_ctx, 0));

            JS_SetPropertyStr(g_ctx, event_obj, "stopPropagation", JS_NewCFunction(g_ctx, js_event_stop_propagation, "stopPropagation", 0));
            JS_SetPropertyStr(g_ctx, event_obj, "stopImmediatePropagation", JS_NewCFunction(g_ctx, js_event_stop_propagation, "stopImmediatePropagation", 0));
            JS_SetPropertyStr(g_ctx, event_obj, "preventDefault", JS_NewCFunction(g_ctx, js_event_prevent_default, "preventDefault", 0));

            JSValue target;
            if (node) {
                target = js_wrap_dom_node(g_ctx, node);
            } else {
                JSValue global_obj = JS_GetGlobalObject(g_ctx);
                target = JS_GetPropertyStr(g_ctx, global_obj, "document");
                JS_FreeValue(g_ctx, global_obj);
            }
            JS_SetPropertyStr(g_ctx, event_obj, "target", JS_DupValue(g_ctx, target));
            JS_SetPropertyStr(g_ctx, event_obj, "currentTarget", JS_DupValue(g_ctx, target));

            JSValue args[1] = { event_obj };
            JSValue ret = JS_Call(g_ctx, g_event_listeners[i].callback, target, 1, args);
            if (JS_IsException(ret)) {
                JSValue exc = JS_GetException(g_ctx);
                const char *err = JS_ToCString(g_ctx, exc);
                print_serial("JS EVENT ERROR: ");
                if (err) { print_serial(err); JS_FreeCString(g_ctx, err); }
                print_serial("\n");
                JS_FreeValue(g_ctx, exc);
            }

            JSValue stopped_val = JS_GetPropertyStr(g_ctx, event_obj, "__stopped");
            if (JS_ToBool(g_ctx, stopped_val)) stopped = 1;
            JS_FreeValue(g_ctx, stopped_val);

            JSValue def_val = JS_GetPropertyStr(g_ctx, event_obj, "defaultPrevented");
            if (JS_ToBool(g_ctx, def_val)) stopped = 1;
            JS_FreeValue(g_ctx, def_val);

            if (JS_IsBool(ret) && !JS_ToBool(g_ctx, ret)) stopped = 1;

            JS_FreeValue(g_ctx, target);
            JS_FreeValue(g_ctx, ret);
            JS_FreeValue(g_ctx, event_obj);

            if (stopped) break;
        }
    }

    // Drain microtasks
    JSContext *pctx;
    while (JS_ExecutePendingJob(g_rt, &pctx) > 0) {}

    return stopped;
}

int js_dispatch_key_event(const char *event_type, const char *key_name, int key_code) {
    if (!g_ctx || !g_rt || !event_type) return 0;

    int stopped = 0;
    for (int i = 0; i < g_event_listener_count; i++) {
        // Dispatched to document / window listeners (node == NULL)
        if (g_event_listeners[i].node == NULL && strcmp(g_event_listeners[i].type, event_type) == 0) {
            if (!JS_IsFunction(g_ctx, g_event_listeners[i].callback)) continue;

            JSValue event_obj = JS_NewObject(g_ctx);
            JS_SetPropertyStr(g_ctx, event_obj, "type", JS_NewString(g_ctx, event_type));
            JS_SetPropertyStr(g_ctx, event_obj, "key", JS_NewString(g_ctx, key_name ? key_name : ""));
            JS_SetPropertyStr(g_ctx, event_obj, "code", JS_NewString(g_ctx, key_name ? key_name : ""));
            JS_SetPropertyStr(g_ctx, event_obj, "keyCode", JS_NewInt32(g_ctx, key_code));
            JS_SetPropertyStr(g_ctx, event_obj, "which", JS_NewInt32(g_ctx, key_code));
            JS_SetPropertyStr(g_ctx, event_obj, "bubbles", JS_NewBool(g_ctx, 1));
            JS_SetPropertyStr(g_ctx, event_obj, "cancelable", JS_NewBool(g_ctx, 1));
            JS_SetPropertyStr(g_ctx, event_obj, "defaultPrevented", JS_NewBool(g_ctx, 0));
            JS_SetPropertyStr(g_ctx, event_obj, "__stopped", JS_NewBool(g_ctx, 0));

            JS_SetPropertyStr(g_ctx, event_obj, "stopPropagation", JS_NewCFunction(g_ctx, js_event_stop_propagation, "stopPropagation", 0));
            JS_SetPropertyStr(g_ctx, event_obj, "stopImmediatePropagation", JS_NewCFunction(g_ctx, js_event_stop_propagation, "stopImmediatePropagation", 0));
            JS_SetPropertyStr(g_ctx, event_obj, "preventDefault", JS_NewCFunction(g_ctx, js_event_prevent_default, "preventDefault", 0));

            JSValue global_obj = JS_GetGlobalObject(g_ctx);
            JSValue target = JS_GetPropertyStr(g_ctx, global_obj, "document");
            JS_SetPropertyStr(g_ctx, event_obj, "target", JS_DupValue(g_ctx, target));
            JS_SetPropertyStr(g_ctx, event_obj, "currentTarget", JS_DupValue(g_ctx, target));

            JSValue args[1] = { event_obj };
            JSValue ret = JS_Call(g_ctx, g_event_listeners[i].callback, target, 1, args);
            if (JS_IsException(ret)) {
                JSValue exc = JS_GetException(g_ctx);
                const char *err = JS_ToCString(g_ctx, exc);
                print_serial("JS KEY EVENT ERROR: ");
                if (err) { print_serial(err); JS_FreeCString(g_ctx, err); }
                print_serial("\n");
                JS_FreeValue(g_ctx, exc);
            }

            JSValue stopped_val = JS_GetPropertyStr(g_ctx, event_obj, "__stopped");
            if (JS_ToBool(g_ctx, stopped_val)) stopped = 1;
            JS_FreeValue(g_ctx, stopped_val);

            JSValue def_val = JS_GetPropertyStr(g_ctx, event_obj, "defaultPrevented");
            if (JS_ToBool(g_ctx, def_val)) stopped = 1;
            JS_FreeValue(g_ctx, def_val);

            if (JS_IsBool(ret) && !JS_ToBool(g_ctx, ret)) stopped = 1;

            JS_FreeValue(g_ctx, target);
            JS_FreeValue(g_ctx, global_obj);
            JS_FreeValue(g_ctx, ret);
            JS_FreeValue(g_ctx, event_obj);

            if (stopped) break;
        }
    }

    // Drain microtasks
    JSContext *pctx;
    while (JS_ExecutePendingJob(g_rt, &pctx) > 0) {}

    return stopped;
}

void js_fire_domcontentloaded(void) {
    if (!g_ctx || !g_rt) return;

    print_serial("JS: Firing DOMContentLoaded event...\n");

    JSValue global_obj = JS_GetGlobalObject(g_ctx);
    JSValue doc_obj = JS_GetPropertyStr(g_ctx, global_obj, "document");
    if (!JS_IsUndefined(doc_obj)) {
        JS_SetPropertyStr(g_ctx, doc_obj, "readyState", JS_NewString(g_ctx, "interactive"));
    }

    // Fire DOMContentLoaded
    js_dispatch_event(NULL, "DOMContentLoaded", 0, 0);

    if (!JS_IsUndefined(doc_obj)) {
        JS_SetPropertyStr(g_ctx, doc_obj, "readyState", JS_NewString(g_ctx, "complete"));
    }
    JS_FreeValue(g_ctx, doc_obj);

    // Fire window load event
    js_dispatch_event(NULL, "load", 0, 0);

    JS_FreeValue(g_ctx, global_obj);
    print_serial("JS: DOMContentLoaded & load completed.\n");
}

// ----------------------------------------------------------------------------
// Engine Lifecycle & Initialization
// ----------------------------------------------------------------------------
void js_init(void) {
    print_serial("JS: Initializing QuickJS ES2023 Engine...\n");

    // Clean up existing instance if any
    for (int i = 0; i < g_event_listener_count; i++) {
        if (g_ctx) JS_FreeValue(g_ctx, g_event_listeners[i].callback);
    }
    g_event_listener_count = 0;

    for (int i = 0; i < MAX_JS_TIMERS; i++) {
        if (g_timers[i].active && g_ctx) {
            JS_FreeValue(g_ctx, g_timers[i].callback);
        }
        g_timers[i].active = 0;
    }

    if (g_ctx) {
        JS_FreeContext(g_ctx);
        g_ctx = NULL;
    }
    if (g_rt) {
        JS_FreeRuntime(g_rt);
        g_rt = NULL;
    }

    g_rt = JS_NewRuntime();
    if (!g_rt) {
        print_serial("JS ERROR: Failed to create QuickJS runtime!\n");
        return;
    }

    // Memory limit: 32MB
    JS_SetMemoryLimit(g_rt, 32 * 1024 * 1024);
    // Stack size: 512KB
    JS_SetMaxStackSize(g_rt, 512 * 1024);

    g_ctx = JS_NewContext(g_rt);
    if (!g_ctx) {
        print_serial("JS ERROR: Failed to create QuickJS context!\n");
        JS_FreeRuntime(g_rt);
        g_rt = NULL;
        return;
    }

    // Register DOM class
    JS_NewClassID(&g_dom_class_id);
    JS_NewClass(g_rt, g_dom_class_id, &js_dom_class_def);

    JSValue global_obj = JS_GetGlobalObject(g_ctx);

    // console object
    JSValue console_obj = JS_NewObject(g_ctx);
    JS_SetPropertyStr(g_ctx, console_obj, "log", JS_NewCFunction(g_ctx, js_console_log, "log", 1));
    JS_SetPropertyStr(g_ctx, console_obj, "warn", JS_NewCFunction(g_ctx, js_console_log, "warn", 1));
    JS_SetPropertyStr(g_ctx, console_obj, "error", JS_NewCFunction(g_ctx, js_console_log, "error", 1));
    JS_SetPropertyStr(g_ctx, global_obj, "console", console_obj);

    // alert
    JS_SetPropertyStr(g_ctx, global_obj, "alert", JS_NewCFunction(g_ctx, js_alert, "alert", 1));

    // document object
    JSValue doc_obj = JS_NewObject(g_ctx);
    JS_SetPropertyStr(g_ctx, doc_obj, "getElementById", JS_NewCFunction(g_ctx, js_doc_get_element_by_id, "getElementById", 1));
    JS_SetPropertyStr(g_ctx, doc_obj, "querySelector", JS_NewCFunction(g_ctx, js_elem_query_selector, "querySelector", 1));
    JS_SetPropertyStr(g_ctx, doc_obj, "querySelectorAll", JS_NewCFunction(g_ctx, js_elem_query_selector_all, "querySelectorAll", 1));
    JS_SetPropertyStr(g_ctx, doc_obj, "createElement", JS_NewCFunction(g_ctx, js_doc_create_element, "createElement", 1));
    JS_SetPropertyStr(g_ctx, doc_obj, "addEventListener", JS_NewCFunction(g_ctx, js_elem_add_event_listener, "addEventListener", 2));
    JS_SetPropertyStr(g_ctx, doc_obj, "readyState", JS_NewString(g_ctx, "loading"));
    JS_SetPropertyStr(g_ctx, doc_obj, "title", JS_NewString(g_ctx, ""));
    JS_SetPropertyStr(g_ctx, doc_obj, "cookie", JS_NewString(g_ctx, ""));

    // Document body & documentElement getters
    JSAtom atom_body = JS_NewAtom(g_ctx, "body");
    JS_DefinePropertyGetSet(g_ctx, doc_obj, atom_body,
        JS_NewCFunction(g_ctx, (JSCFunction *)js_doc_get_body, "get_body", 0),
        JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(g_ctx, atom_body);

    JSAtom atom_de = JS_NewAtom(g_ctx, "documentElement");
    JS_DefinePropertyGetSet(g_ctx, doc_obj, atom_de,
        JS_NewCFunction(g_ctx, (JSCFunction *)js_doc_get_document_element, "get_documentElement", 0),
        JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(g_ctx, atom_de);

    JS_SetPropertyStr(g_ctx, global_obj, "document", doc_obj);

    // window object methods
    JS_SetPropertyStr(g_ctx, global_obj, "setTimeout", JS_NewCFunction(g_ctx, js_set_timeout, "setTimeout", 2));
    JS_SetPropertyStr(g_ctx, global_obj, "setInterval", JS_NewCFunction(g_ctx, js_set_interval, "setInterval", 2));
    JS_SetPropertyStr(g_ctx, global_obj, "clearTimeout", JS_NewCFunction(g_ctx, js_clear_timeout, "clearTimeout", 1));
    JS_SetPropertyStr(g_ctx, global_obj, "clearInterval", JS_NewCFunction(g_ctx, js_clear_timeout, "clearInterval", 1));
    JS_SetPropertyStr(g_ctx, global_obj, "requestAnimationFrame", JS_NewCFunction(g_ctx, js_request_animation_frame, "requestAnimationFrame", 1));
    JS_SetPropertyStr(g_ctx, global_obj, "cancelAnimationFrame", JS_NewCFunction(g_ctx, js_cancel_animation_frame, "cancelAnimationFrame", 1));
    JS_SetPropertyStr(g_ctx, global_obj, "getComputedStyle", JS_NewCFunction(g_ctx, js_get_computed_style, "getComputedStyle", 1));
    JS_SetPropertyStr(g_ctx, global_obj, "addEventListener", JS_NewCFunction(g_ctx, js_elem_add_event_listener, "addEventListener", 2));

    JS_SetPropertyStr(g_ctx, global_obj, "window", JS_DupValue(g_ctx, global_obj));
    JS_SetPropertyStr(g_ctx, global_obj, "self", JS_DupValue(g_ctx, global_obj));
    JS_SetPropertyStr(g_ctx, global_obj, "top", JS_DupValue(g_ctx, global_obj));

    // window innerWidth and innerHeight getters
    JSAtom atom_iw = JS_NewAtom(g_ctx, "innerWidth");
    JS_DefinePropertyGetSet(g_ctx, global_obj, atom_iw,
        JS_NewCFunction(g_ctx, (JSCFunction *)js_win_get_inner_width, "get_innerWidth", 0),
        JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(g_ctx, atom_iw);

    JSAtom atom_ih = JS_NewAtom(g_ctx, "innerHeight");
    JS_DefinePropertyGetSet(g_ctx, global_obj, atom_ih,
        JS_NewCFunction(g_ctx, (JSCFunction *)js_win_get_inner_height, "get_innerHeight", 0),
        JS_UNDEFINED, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(g_ctx, atom_ih);

    // localStorage object
    JSValue ls_obj = JS_NewObject(g_ctx);
    JS_SetPropertyStr(g_ctx, ls_obj, "getItem", JS_NewCFunction(g_ctx, js_localstorage_get_item, "getItem", 1));
    JS_SetPropertyStr(g_ctx, ls_obj, "setItem", JS_NewCFunction(g_ctx, js_localstorage_set_item, "setItem", 2));
    JS_SetPropertyStr(g_ctx, ls_obj, "removeItem", JS_NewCFunction(g_ctx, js_localstorage_remove_item, "removeItem", 1));
    JS_SetPropertyStr(g_ctx, ls_obj, "clear", JS_NewCFunction(g_ctx, js_localstorage_clear, "clear", 0));
    JS_SetPropertyStr(g_ctx, global_obj, "localStorage", ls_obj);

    // location object
    JSValue loc_obj = JS_NewObject(g_ctx);
    JS_SetPropertyStr(g_ctx, loc_obj, "href", JS_NewString(g_ctx, ""));
    JS_SetPropertyStr(g_ctx, loc_obj, "hostname", JS_NewString(g_ctx, ""));
    JS_SetPropertyStr(g_ctx, global_obj, "location", loc_obj);

    // Math.evaluate
    JSValue math_obj = JS_GetPropertyStr(g_ctx, global_obj, "Math");
    if (!JS_IsUndefined(math_obj)) {
        JS_SetPropertyStr(g_ctx, math_obj, "evaluate", JS_NewCFunction(g_ctx, js_math_evaluate, "evaluate", 1));
        JS_FreeValue(g_ctx, math_obj);
    }

    // window.onload getter/setter
    JSAtom atom_onload = JS_NewAtom(g_ctx, "onload");
    JS_DefinePropertyGetSet(g_ctx, global_obj, atom_onload,
        JS_NewCFunction(g_ctx, (JSCFunction *)js_win_get_onload, "get_onload", 0),
        JS_NewCFunction(g_ctx, (JSCFunction *)js_win_set_onload, "set_onload", 1),
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeAtom(g_ctx, atom_onload);

    // console_log global alias
    JS_SetPropertyStr(g_ctx, global_obj, "console_log", JS_NewCFunction(g_ctx, js_console_log, "console_log", 1));

    JS_FreeValue(g_ctx, global_obj);

    print_serial("JS: QuickJS ES2023 Engine Ready!\n");
}

// ----------------------------------------------------------------------------
// Script Execution
// ----------------------------------------------------------------------------
void js_execute(const char *source) {
    if (!g_ctx || !source || source[0] == '\0') return;

    size_t len = strlen(source);
    if (len > 512 * 1024) {
        print_serial("JS: Script skipped (exceeds 512KB safety limit)\n");
        return;
    }

    print_serial("JS: Executing script via QuickJS ES2023...\n");
    JSValue ret = JS_Eval(g_ctx, source, len, "<script>", JS_EVAL_TYPE_GLOBAL);

    if (JS_IsException(ret)) {
        JSValue exc = JS_GetException(g_ctx);
        const char *err = JS_ToCString(g_ctx, exc);
        print_serial("JS EXCEPTION: ");
        if (err) {
            print_serial(err);
            JS_FreeCString(g_ctx, err);
        }
        print_serial("\n");
        JS_FreeValue(g_ctx, exc);
    } else {
        print_serial("JS: Script completed successfully.\n");
    }
    JS_FreeValue(g_ctx, ret);

    // Drain Promise / async jobs
    JSContext *pctx;
    while (JS_ExecutePendingJob(g_rt, &pctx) > 0) {}
}
