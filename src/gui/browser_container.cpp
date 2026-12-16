#include "browser_container.h"
#include "../lib/litehtml/include/litehtml/render_item.h"
extern "C" {
    #include <cairo.h>
    #include "../kernel/wm/window.h"
    #include "ttf_font.h"
    #include <stdio.h>

    int http_get(const char* url, char* response, int max_len);
    int https_get(const char* url, char* response, int max_len);
    void* kmalloc(size_t size);
    void kfree(void* ptr);
    void print_serial(const char*);
    int is_ad_tracker_domain(const char* url_or_host);
    extern int layout_dirty;
    int vfs_open(const char *path, int flags);
    int vfs_read(int fd, uint8_t *buf, uint32_t size);
    void vfs_close(int fd);
    
    unsigned char *stbi_load_from_memory(unsigned char const *buffer, int len, int *x, int *y, int *channels_in_file, int desired_channels);
    void stbi_image_free(void *retval_from_stbi_load);
    
    void* __dso_handle = nullptr;
    int __cxa_atexit(void (*)(void*), void*, void*) {
        return 0;
    }
    
    int __cxa_guard_acquire(long* g) {
        return !*(char*)(g);
    }
    void __cxa_guard_release(long* g) {
        *(char*)g = 1;
    }
    void __cxa_guard_abort(long* g) {
        (void)g;
    }

    double round(double x) {
        return (double)(int)(x + 0.5);
    }
}

extern "C" int vsnprintf(char *buf, size_t size, const char *fmt, va_list args);

namespace EA {
namespace StdC {
    int Vsnprintf(char* pDestination, size_t n, const char* pFormat, va_list arguments) {
        return vsnprintf(pDestination, n, pFormat, arguments);
    }
}
}

browser_container::browser_container() {
    m_viewport.width = 800;
    m_viewport.height = 600;
}

browser_container::~browser_container() {
    for (auto& pair : m_image_cache) {
        if (pair.second.data) {
            stbi_image_free(pair.second.data);
        }
    }
}

static std::string resolve_url(const std::string& url, const std::string& base) {
    if (url.length() >= 2 && url[0] == '/' && url[1] == '/') {
        if (base.find("http://") == 0) return "http:" + url;
        return "https:" + url;
    }
    if (url.find("http://") == 0 || url.find("https://") == 0 || url.find("file://") == 0) {
        return url;
    }
    if (base.empty()) return url;
    
    if (base.find("file://") == 0) {
        size_t slash_pos = base.rfind('/');
        if (slash_pos != std::string::npos && slash_pos >= 7) {
            return base.substr(0, slash_pos + 1) + url;
        } else {
            return base + "/" + url;
        }
    }

    if (url[0] == '/') {
        size_t proto_end = base.find("://");
        size_t slash_pos = (proto_end != std::string::npos) ? base.find('/', proto_end + 3) : base.find('/');
        if (slash_pos != std::string::npos) {
            return base.substr(0, slash_pos) + url;
        } else {
            return base + url;
        }
    } else {
        size_t proto_end = base.find("://");
        size_t min_slash = (proto_end != std::string::npos) ? (proto_end + 2) : 0;
        size_t slash_pos = base.rfind('/');
        if (slash_pos != std::string::npos && slash_pos > min_slash) {
            return base.substr(0, slash_pos + 1) + url;
        } else {
            std::string res = base;
            if (res.empty() || res.back() != '/') res += '/';
            return res + url;
        }
    }
}

litehtml::uint_ptr browser_container::create_font(const litehtml::font_description& descr, const litehtml::document* doc, litehtml::font_metrics* fm) {
    (void)doc;
    int size = descr.size;
    if (size <= 0) size = 14;

    int slot = 0;
    std::string family_lower = descr.family;
    for (char &c : family_lower) {
        if (c >= 'A' && c <= 'Z') c += ('a' - 'A');
    }

    if (family_lower.find("awesome") != std::string::npos ||
        family_lower.find("fa-") != std::string::npos ||
        family_lower.find("icon") != std::string::npos) {
        slot = 1;
    }

    if (fm) {
        fm->ascent = (int)(size * 0.85f);
        fm->descent = (int)(size * 0.25f);
        fm->height = (int)(size * 1.35f);
        fm->x_height = size / 2;
        fm->draw_spaces = true;
    }
    return (litehtml::uint_ptr)((slot << 16) | (size & 0xFFFF));
}

void browser_container::delete_font(litehtml::uint_ptr hFont) {
    (void)hFont;
}

litehtml::pixel_t browser_container::text_width(const char* text, litehtml::uint_ptr hFont) {
    if (!text || !text[0]) return 0;
    int slot = (int)(hFont >> 16);
    int size = (int)(hFont & 0xFFFF);
    if (size < 6 || size > 96) size = 14;
    return (litehtml::pixel_t)ttf_text_width_size(slot, (float)size, text);
}

void browser_container::draw_text(litehtml::uint_ptr hdc, const char* text, litehtml::uint_ptr hFont, litehtml::web_color color, const litehtml::position& pos) {
    window_t* ctx = (window_t*)hdc;
    if (!ctx || !text || !text[0]) return;
    
    int slot = (int)(hFont >> 16);
    int size = (int)(hFont & 0xFFFF);
    if (size < 6 || size > 96) size = 14;
    uint32_t col = (color.alpha << 24) | (color.red << 16) | (color.green << 8) | color.blue;
    ttf_draw_text_size(ctx, slot, (float)size, pos.x, pos.y, text, col);
}

litehtml::pixel_t browser_container::pt_to_px(float pt) const {
    return (litehtml::pixel_t)(pt * 96 / 72.0);
}

litehtml::pixel_t browser_container::get_default_font_size() const {
    return 16;
}

const char* browser_container::get_default_font_name() const {
    return "Arial";
}

void browser_container::draw_list_marker(litehtml::uint_ptr hdc, const litehtml::list_marker& marker) {
    window_t* ctx = (window_t*)hdc;
    if (!ctx || !ctx->surface) return;
    cairo_surface_t* surface = cairo_image_surface_create_for_data(
        (unsigned char*)ctx->surface, CAIRO_FORMAT_ARGB32,
        ctx->surface_w, ctx->surface_h, ctx->surface_w * 4);
    if (!surface) return;
    cairo_t* cr = cairo_create(surface);
    if (cr) {
        cairo_set_source_rgba(cr, marker.color.red / 255.0, marker.color.green / 255.0, marker.color.blue / 255.0, marker.color.alpha / 255.0);
        double cx = marker.pos.x + marker.pos.width / 2.0;
        double cy = marker.pos.y + marker.pos.height / 2.0;
        double r = marker.pos.width / 2.0;
        if (r < 2.0) r = 2.0;
        if (marker.marker_type == litehtml::list_style_type_circle) {
            cairo_arc(cr, cx, cy, r, 0, 6.2831853);
            cairo_set_line_width(cr, 1.5);
            cairo_stroke(cr);
        } else if (marker.marker_type == litehtml::list_style_type_square) {
            cairo_rectangle(cr, marker.pos.x, marker.pos.y, marker.pos.width, marker.pos.height);
            cairo_fill(cr);
        } else {
            cairo_arc(cr, cx, cy, r, 0, 6.2831853);
            cairo_fill(cr);
        }
        cairo_destroy(cr);
    }
    cairo_surface_destroy(surface);
}

void browser_container::load_image(const char* src, const char* baseurl, bool redraw_on_ready) {
    if (!src) return;
    std::string base = baseurl ? baseurl : m_base_url.c_str();
    std::string full_url = resolve_url(src, base);
    
    if (m_image_cache.find(full_url) != m_image_cache.end()) return;
    
    if (is_ad_tracker_domain(full_url.c_str())) {
        print_serial("ADBLOCK: Dropped ad image: ");
        print_serial(full_url.c_str());
        print_serial("\n");
        return;
    }
    
    print_serial("BROWSER: Fetching image: ");
    print_serial(full_url.c_str());
    print_serial("\n");
    
    int max_len = 2 * 1024 * 1024; // 2MB max
    char* buf = (char*)kmalloc(max_len);
    if (!buf) return;
    
    int len = 0;
    if (full_url.find("https://") == 0) len = https_get(full_url.c_str(), buf, max_len);
    else if (full_url.find("http://") == 0) len = http_get(full_url.c_str(), buf, max_len);
    
    if (len > 0) {
        int w, h, c;
        unsigned char* pixels = stbi_load_from_memory((unsigned char*)buf, len, &w, &h, &c, 4);
        if (pixels) {
            cached_image img = {w, h, 4, pixels};
            m_image_cache[full_url] = img;
            layout_dirty = 1;
            print_serial("BROWSER: Decoded image successfully\n");
        } else {
            print_serial("BROWSER: Image decode failed\n");
        }
    }
    kfree(buf);
}

void browser_container::get_image_size(const char* src, const char* baseurl, litehtml::size& sz) {
    sz.width = 0;
    sz.height = 0;
    if (!src) return;
    std::string base = baseurl ? baseurl : m_base_url.c_str();
    std::string full_url = resolve_url(src, base);
    
    auto it = m_image_cache.find(full_url);
    if (it != m_image_cache.end()) {
        sz.width = it->second.width;
        sz.height = it->second.height;
    }
}

void browser_container::draw_image(litehtml::uint_ptr hdc, const litehtml::background_layer& layer, const std::string& url, const std::string& base_url) {
    window_t* ctx = (window_t*)hdc;
    if (!ctx) return;
    
    std::string base = base_url.empty() ? m_base_url.c_str() : base_url;
    std::string full_url = resolve_url(url, base);
    
    auto it = m_image_cache.find(full_url);
    if (it != m_image_cache.end()) {
        cached_image& img = it->second;
        uint32_t* buf32 = (uint32_t*)kmalloc(img.width * img.height * 4);
        if (!buf32) return;
        
        for (int i = 0; i < img.width * img.height; ++i) {
            uint8_t r = img.data[i*4 + 0];
            uint8_t g = img.data[i*4 + 1];
            uint8_t b = img.data[i*4 + 2];
            uint8_t a = img.data[i*4 + 3];
            buf32[i] = (a << 24) | (r << 16) | (g << 8) | b;
        }
        
        winmgr_blend_blit(ctx, layer.clip_box.x, layer.clip_box.y, buf32, img.width, img.height, 0, 0, layer.clip_box.width, layer.clip_box.height, 255);
        
        kfree(buf32);
    }
}

void browser_container::draw_solid_fill(litehtml::uint_ptr hdc, const litehtml::background_layer& layer, const litehtml::web_color& color) {
    window_t* ctx = (window_t*)hdc;
    if (!ctx || !ctx->surface) return;
    if (color.alpha > 0) {
        cairo_surface_t* surface = cairo_image_surface_create_for_data(
            (unsigned char*)ctx->surface, CAIRO_FORMAT_ARGB32,
            ctx->surface_w, ctx->surface_h, ctx->surface_w * 4);
        if (surface) {
            cairo_t* cr = cairo_create(surface);
            if (cr) {
                cairo_set_source_rgba(cr, color.red / 255.0, color.green / 255.0, color.blue / 255.0, color.alpha / 255.0);
                cairo_rectangle(cr, layer.clip_box.x, layer.clip_box.y, layer.clip_box.width, layer.clip_box.height);
                cairo_fill(cr);
                cairo_destroy(cr);
            }
            cairo_surface_destroy(surface);
        } else {
            uint32_t col = (color.alpha << 24) | (color.red << 16) | (color.green << 8) | color.blue;
            winmgr_fill_rect(ctx, layer.clip_box.x, layer.clip_box.y, layer.clip_box.width, layer.clip_box.height, col);
        }
    }
}

void browser_container::draw_linear_gradient(litehtml::uint_ptr hdc, const litehtml::background_layer& layer, const litehtml::background_layer::linear_gradient& gradient) {
    window_t* ctx = (window_t*)hdc;
    if (!ctx || !ctx->surface) return;
    cairo_surface_t* surface = cairo_image_surface_create_for_data(
        (unsigned char*)ctx->surface, CAIRO_FORMAT_ARGB32,
        ctx->surface_w, ctx->surface_h, ctx->surface_w * 4);
    if (!surface) return;
    cairo_t* cr = cairo_create(surface);
    if (cr) {
        cairo_pattern_t* pat = cairo_pattern_create_linear(gradient.start.x, gradient.start.y, gradient.end.x, gradient.end.y);
        if (pat) {
            for (const auto& pt : gradient.color_points) {
                cairo_pattern_add_color_stop_rgba(pat, pt.offset,
                    pt.color.red / 255.0, pt.color.green / 255.0, pt.color.blue / 255.0, pt.color.alpha / 255.0);
            }
            cairo_set_source(cr, pat);
            cairo_rectangle(cr, layer.clip_box.x, layer.clip_box.y, layer.clip_box.width, layer.clip_box.height);
            cairo_fill(cr);
            cairo_pattern_destroy(pat);
        }
        cairo_destroy(cr);
    }
    cairo_surface_destroy(surface);
}

void browser_container::draw_radial_gradient(litehtml::uint_ptr hdc, const litehtml::background_layer& layer, const litehtml::background_layer::radial_gradient& gradient) {
    window_t* ctx = (window_t*)hdc;
    if (!ctx || !ctx->surface) return;
    cairo_surface_t* surface = cairo_image_surface_create_for_data(
        (unsigned char*)ctx->surface, CAIRO_FORMAT_ARGB32,
        ctx->surface_w, ctx->surface_h, ctx->surface_w * 4);
    if (!surface) return;
    cairo_t* cr = cairo_create(surface);
    if (cr) {
        cairo_pattern_t* pat = cairo_pattern_create_radial(
            gradient.position.x, gradient.position.y, 0,
            gradient.position.x, gradient.position.y, gradient.radius.x);
        if (pat) {
            for (const auto& pt : gradient.color_points) {
                cairo_pattern_add_color_stop_rgba(pat, pt.offset,
                    pt.color.red / 255.0, pt.color.green / 255.0, pt.color.blue / 255.0, pt.color.alpha / 255.0);
            }
            cairo_set_source(cr, pat);
            cairo_rectangle(cr, layer.clip_box.x, layer.clip_box.y, layer.clip_box.width, layer.clip_box.height);
            cairo_fill(cr);
            cairo_pattern_destroy(pat);
        }
        cairo_destroy(cr);
    }
    cairo_surface_destroy(surface);
}

void browser_container::draw_conic_gradient(litehtml::uint_ptr hdc, const litehtml::background_layer& layer, const litehtml::background_layer::conic_gradient& gradient) {
    (void)hdc;
    (void)layer;
    (void)gradient;
}

void browser_container::draw_borders(litehtml::uint_ptr hdc, const litehtml::borders& borders, const litehtml::position& draw_pos, bool root) {
    (void)root;
    window_t* ctx = (window_t*)hdc;
    if (!ctx || !ctx->surface) return;

    cairo_surface_t* surface = cairo_image_surface_create_for_data(
        (unsigned char*)ctx->surface, CAIRO_FORMAT_ARGB32,
        ctx->surface_w, ctx->surface_h, ctx->surface_w * 4);
    if (!surface) return;
    cairo_t* cr = cairo_create(surface);
    if (cr) {
        if (borders.top.width > 0 && borders.top.color.alpha > 0) {
            cairo_set_source_rgba(cr, borders.top.color.red / 255.0, borders.top.color.green / 255.0, borders.top.color.blue / 255.0, borders.top.color.alpha / 255.0);
            cairo_rectangle(cr, draw_pos.x, draw_pos.y, draw_pos.width, borders.top.width);
            cairo_fill(cr);
        }
        if (borders.bottom.width > 0 && borders.bottom.color.alpha > 0) {
            cairo_set_source_rgba(cr, borders.bottom.color.red / 255.0, borders.bottom.color.green / 255.0, borders.bottom.color.blue / 255.0, borders.bottom.color.alpha / 255.0);
            cairo_rectangle(cr, draw_pos.x, draw_pos.bottom() - borders.bottom.width, draw_pos.width, borders.bottom.width);
            cairo_fill(cr);
        }
        if (borders.left.width > 0 && borders.left.color.alpha > 0) {
            cairo_set_source_rgba(cr, borders.left.color.red / 255.0, borders.left.color.green / 255.0, borders.left.color.blue / 255.0, borders.left.color.alpha / 255.0);
            cairo_rectangle(cr, draw_pos.x, draw_pos.y, borders.left.width, draw_pos.height);
            cairo_fill(cr);
        }
        if (borders.right.width > 0 && borders.right.color.alpha > 0) {
            cairo_set_source_rgba(cr, borders.right.color.red / 255.0, borders.right.color.green / 255.0, borders.right.color.blue / 255.0, borders.right.color.alpha / 255.0);
            cairo_rectangle(cr, draw_pos.right() - borders.right.width, draw_pos.y, borders.right.width, draw_pos.height);
            cairo_fill(cr);
        }
        cairo_destroy(cr);
    }
    cairo_surface_destroy(surface);
}

void browser_container::set_caption(const char* caption) {
    (void)caption;
    // printf("Title: %s\n", caption);
}

void browser_container::set_base_url(const char* base_url) {
    if (base_url) m_base_url = base_url;
    else m_base_url = "";
}

void browser_container::link(const std::shared_ptr<litehtml::document>& doc, const litehtml::element::ptr& el) {
    (void)doc;
    (void)el;
}

void browser_container::on_anchor_click(const char* url, const litehtml::element::ptr& el) {
    (void)url;
    (void)el;
    // printf("Click on: %s\n", url);
}

void browser_container::on_mouse_event(const litehtml::element::ptr& el, litehtml::mouse_event event) {
    (void)el;
    (void)event;
}

void browser_container::set_cursor(const char* cursor) {
    (void)cursor;
}

void browser_container::transform_text(litehtml::string& text, litehtml::text_transform tt) {
    if (text.empty()) return;
    if (tt == litehtml::text_transform_capitalize) {
        text[0] = toupper(text[0]);
    } else if (tt == litehtml::text_transform_uppercase) {
        for (size_t i = 0; i < text.length(); ++i) text[i] = toupper(text[i]);
    } else if (tt == litehtml::text_transform_lowercase) {
        for (size_t i = 0; i < text.length(); ++i) text[i] = tolower(text[i]);
    }
}

// ----------------------------------------------------------------------------
// Modern CSS Preprocessor: CSS Variables & Viewport Units Engine
// Resolves:
//   - CSS Custom Properties (--variable: value;)
//   - var(--variable) and var(--variable, fallback)
//   - Viewport units: vw, vh, vmin, vmax -> px
// ----------------------------------------------------------------------------
static std::map<std::string, std::string> s_global_css_vars;

static void extract_css_variables(const std::string& css, std::map<std::string, std::string>& vars) {
    size_t pos = 0;
    while (pos < css.length()) {
        size_t var_start = css.find("--", pos);
        if (var_start == std::string::npos) break;
        
        size_t colon = css.find(':', var_start);
        if (colon == std::string::npos) break;
        
        size_t semi = css.find(';', var_start);
        size_t brace = css.find('{', var_start);
        if (semi != std::string::npos && semi < colon) { pos = semi + 1; continue; }
        if (brace != std::string::npos && brace < colon) { pos = brace + 1; continue; }
        
        std::string var_name = css.substr(var_start, colon - var_start);
        while (!var_name.empty() && (var_name.back() == ' ' || var_name.back() == '\t')) var_name.pop_back();
        
        size_t val_end = css.find(';', colon);
        size_t brace_end = css.find('}', colon);
        if (brace_end != std::string::npos && (val_end == std::string::npos || brace_end < val_end)) {
            val_end = brace_end;
        }
        if (val_end == std::string::npos) break;
        
        size_t val_start = colon + 1;
        while (val_start < val_end && (css[val_start] == ' ' || css[val_start] == '\t' || css[val_start] == '\r' || css[val_start] == '\n')) val_start++;
        size_t val_stop = val_end;
        while (val_stop > val_start && (css[val_stop - 1] == ' ' || css[val_stop - 1] == '\t' || css[val_stop - 1] == '\r' || css[val_stop - 1] == '\n')) val_stop--;
        
        if (val_stop > val_start) {
            std::string var_val = css.substr(val_start, val_stop - val_start);
            vars[var_name] = var_val;
        }
        
        pos = val_end + 1;
    }
}

static double parse_double(const char* s) {
    if (!s) return 0.0;
    double res = 0.0;
    while (*s >= '0' && *s <= '9') {
        res = res * 10.0 + (*s - '0');
        s++;
    }
    if (*s == '.') {
        s++;
        double frac = 0.1;
        while (*s >= '0' && *s <= '9') {
            res += (*s - '0') * frac;
            frac *= 0.1;
            s++;
        }
    }
    return res;
}

static std::string resolve_modern_css(const std::string& input, int vp_w, int vp_h) {
    if (vp_w <= 0) vp_w = 800;
    if (vp_h <= 0) vp_h = 600;
    
    // 1. Extract newly defined variables into global dictionary
    extract_css_variables(input, s_global_css_vars);
    
    // Provide standard fallbacks tailored to Frosted Lilac (PureOS theme)
    bool is_pureos_theme = (input.find("theme-lilac") != std::string::npos ||
                           input.find("Frosted Lilac") != std::string::npos ||
                           input.find("pureos") != std::string::npos ||
                           s_global_css_vars.empty());
    if (is_pureos_theme) {
        s_global_css_vars["--color-bg"] = "#ede8f5";
        s_global_css_vars["--color-bg-grid"] = "rgba(108, 92, 150, 0.07)";
        s_global_css_vars["--color-surface"] = "rgba(255, 255, 255, 0.88)";
        s_global_css_vars["--color-surface-solid"] = "#f8f6fc";
        s_global_css_vars["--color-surface-hover"] = "rgba(230, 224, 243, 0.9)";
        s_global_css_vars["--color-surface-border"] = "rgba(108, 92, 150, 0.2)";
        s_global_css_vars["--color-surface-border-active"] = "rgba(108, 92, 150, 0.5)";
        s_global_css_vars["--color-primary-text"] = "#2d2540";
        s_global_css_vars["--color-secondary-text"] = "#5c5175";
        s_global_css_vars["--color-muted-text"] = "#8a80a0";
        s_global_css_vars["--color-accent"] = "#74c043";
        s_global_css_vars["--color-accent-rgb"] = "116, 192, 67";
        s_global_css_vars["--color-highlight"] = "#c06080";
        s_global_css_vars["--color-lime"] = "#74c043";
        s_global_css_vars["--color-purple"] = "#8872b0";
        s_global_css_vars["--color-card-bg"] = "#ffffff";
        s_global_css_vars["--border-color"] = "rgba(108, 92, 150, 0.2)";
    } else {
        if (s_global_css_vars.find("--color-bg") == s_global_css_vars.end()) s_global_css_vars["--color-bg"] = "#ede8f5";
        if (s_global_css_vars.find("--color-primary-text") == s_global_css_vars.end()) s_global_css_vars["--color-primary-text"] = "#2d2540";
        if (s_global_css_vars.find("--color-secondary-text") == s_global_css_vars.end()) s_global_css_vars["--color-secondary-text"] = "#5c5175";
        if (s_global_css_vars.find("--color-accent") == s_global_css_vars.end()) s_global_css_vars["--color-accent"] = "#74c043";
        if (s_global_css_vars.find("--color-card-bg") == s_global_css_vars.end()) s_global_css_vars["--color-card-bg"] = "#ffffff";
        if (s_global_css_vars.find("--border-color") == s_global_css_vars.end()) s_global_css_vars["--border-color"] = "rgba(108, 92, 150, 0.2)";
    }
    
    // 2. Expand variable-to-variable references
    for (int pass = 0; pass < 3; pass++) {
        for (auto& kv : s_global_css_vars) {
            std::string& val = kv.second;
            size_t vpos = val.find("var(");
            if (vpos != std::string::npos) {
                size_t close_paren = val.find(')', vpos);
                if (close_paren != std::string::npos) {
                    std::string inside = val.substr(vpos + 4, close_paren - (vpos + 4));
                    size_t comma = inside.find(',');
                    std::string ref_name = (comma != std::string::npos) ? inside.substr(0, comma) : inside;
                    while (!ref_name.empty() && (ref_name.front() == ' ' || ref_name.front() == '\t')) ref_name.erase(ref_name.begin());
                    while (!ref_name.empty() && (ref_name.back() == ' ' || ref_name.back() == '\t')) ref_name.pop_back();
                    
                    if (s_global_css_vars.count(ref_name)) {
                        val.replace(vpos, (close_paren + 1) - vpos, s_global_css_vars[ref_name]);
                    }
                }
            }
        }
    }
    
    std::string out;
    out.reserve(input.length() + 1024);
    
    // 3. Replace all var(...) and viewport units
    size_t i = 0;
    while (i < input.length()) {
        if (i + 4 <= input.length() && input.compare(i, 4, "var(") == 0) {
            size_t close_paren = input.find(')', i + 4);
            if (close_paren != std::string::npos) {
                std::string inside = input.substr(i + 4, close_paren - (i + 4));
                size_t comma = inside.find(',');
                std::string vname = (comma != std::string::npos) ? inside.substr(0, comma) : inside;
                std::string fallback = (comma != std::string::npos) ? inside.substr(comma + 1) : "";
                
                while (!vname.empty() && (vname.front() == ' ' || vname.front() == '\t')) vname.erase(vname.begin());
                while (!vname.empty() && (vname.back() == ' ' || vname.back() == '\t')) vname.pop_back();
                while (!fallback.empty() && (fallback.front() == ' ' || fallback.front() == '\t')) fallback.erase(fallback.begin());
                while (!fallback.empty() && (fallback.back() == ' ' || fallback.back() == '\t')) fallback.pop_back();
                
                if (s_global_css_vars.count(vname)) {
                    out += s_global_css_vars[vname];
                } else if (!fallback.empty()) {
                    out += fallback;
                }
                i = close_paren + 1;
                continue;
            }
        }
        
        // Check for viewport units
        if (input[i] >= '0' && input[i] <= '9') {
            size_t num_start = i;
            while (i < input.length() && ((input[i] >= '0' && input[i] <= '9') || input[i] == '.')) {
                i++;
            }
            if (i < input.length()) {
                double num_val = parse_double(input.substr(num_start, i - num_start).c_str());
                if (i + 2 <= input.length() && input[i] == 'v' && input[i+1] == 'w' &&
                    (i + 2 == input.length() || !((input[i+2] >= 'a' && input[i+2] <= 'z') || (input[i+2] >= 'A' && input[i+2] <= 'Z') || (input[i+2] >= '0' && input[i+2] <= '9')))) {
                    int px = (int)(num_val * vp_w / 100.0 + 0.5);
                    if (px < 1 && num_val > 0) px = 1;
                    char pbuf[32]; snprintf(pbuf, sizeof(pbuf), "%dpx", px);
                    out += pbuf;
                    i += 2;
                    continue;
                } else if (i + 2 <= input.length() && input[i] == 'v' && input[i+1] == 'h' &&
                    (i + 2 == input.length() || !((input[i+2] >= 'a' && input[i+2] <= 'z') || (input[i+2] >= 'A' && input[i+2] <= 'Z') || (input[i+2] >= '0' && input[i+2] <= '9')))) {
                    int px = (int)(num_val * vp_h / 100.0 + 0.5);
                    if (px < 1 && num_val > 0) px = 1;
                    char pbuf[32]; snprintf(pbuf, sizeof(pbuf), "%dpx", px);
                    out += pbuf;
                    i += 2;
                    continue;
                }
            }
            out += input.substr(num_start, i - num_start);
            continue;
        }
        
        out += input[i++];
    }
    
    return out;
}

static std::string preprocess_html_modern_css(const char* html, int vp_w, int vp_h) {
    if (!html) return "";
    std::string s(html);
    if (strstr(html, "theme-lilac") || strstr(html, "theme-light") || strstr(html, "pureos330") || strstr(html, "Pure OS")) {
        s_global_css_vars["--color-bg"] = "#ede8f5";
        s_global_css_vars["--color-bg-grid"] = "rgba(108, 92, 150, 0.07)";
        s_global_css_vars["--color-surface"] = "rgba(255, 255, 255, 0.88)";
        s_global_css_vars["--color-surface-solid"] = "#f8f6fc";
        s_global_css_vars["--color-surface-hover"] = "rgba(230, 224, 243, 0.9)";
        s_global_css_vars["--color-surface-border"] = "rgba(108, 92, 150, 0.2)";
        s_global_css_vars["--color-surface-border-active"] = "rgba(108, 92, 150, 0.5)";
        s_global_css_vars["--color-primary-text"] = "#2d2540";
        s_global_css_vars["--color-secondary-text"] = "#5c5175";
        s_global_css_vars["--color-muted-text"] = "#8a80a0";
        s_global_css_vars["--color-accent"] = "#74c043";
        s_global_css_vars["--color-accent-rgb"] = "116, 192, 67";
        s_global_css_vars["--color-highlight"] = "#c06080";
        s_global_css_vars["--color-lime"] = "#74c043";
        s_global_css_vars["--color-purple"] = "#8872b0";
        s_global_css_vars["--color-card-bg"] = "#ffffff";
        s_global_css_vars["--border-color"] = "rgba(108, 92, 150, 0.2)";
    }
    size_t pos = 0;
    while (pos < s.length()) {
        size_t style_start = s.find("<style", pos);
        if (style_start == std::string::npos) break;
        size_t tag_close = s.find('>', style_start);
        if (tag_close == std::string::npos) break;
        size_t style_end = s.find("</style>", tag_close);
        if (style_end == std::string::npos) break;
        
        std::string raw_css = s.substr(tag_close + 1, style_end - (tag_close + 1));
        std::string resolved = resolve_modern_css(raw_css, vp_w, vp_h);
        s.replace(tag_close + 1, style_end - (tag_close + 1), resolved);
        
        pos = tag_close + 1 + resolved.length() + 8;
    }
    return s;
}

void browser_container::import_css(litehtml::string& text, const litehtml::string& url, litehtml::string& baseurl) {
    const char* u = url.c_str();
    while (*u == ' ' || *u == '\t' || *u == '\r' || *u == '\n') u++;
    std::string trimmed_url(u);
    while (!trimmed_url.empty() && (trimmed_url.back() == ' ' || trimmed_url.back() == '\t' || trimmed_url.back() == '\r' || trimmed_url.back() == '\n')) {
        trimmed_url.pop_back();
    }

    std::string base = baseurl.empty() ? m_base_url.c_str() : baseurl.c_str();
    std::string full_url = resolve_url(trimmed_url.c_str(), base);
    
    print_serial("BROWSER: import_css fetching: ");
    print_serial(full_url.c_str());
    print_serial("\n");
    
    if (is_ad_tracker_domain(full_url.c_str())) {
        print_serial("ADBLOCK: Dropped ad stylesheet: ");
        print_serial(full_url.c_str());
        print_serial("\n");
        return;
    }
    
    baseurl = full_url.c_str();
    
    // 2. Fetch over network or file
    int max_len = 1024 * 1024; // 1MB buffer for CSS
    char* buf = (char*)kmalloc(max_len);
    if (!buf) {
        print_serial("BROWSER: import_css kmalloc failed\n");
        return;
    }
    
    int len = 0;
    if (full_url.find("https://") == 0) {
        len = https_get(full_url.c_str(), buf, max_len);
    } else if (full_url.find("http://") == 0) {
        len = http_get(full_url.c_str(), buf, max_len);
    } else if (full_url.find("file://") == 0) {
        const char *raw_path = full_url.c_str() + 7;
        char vfs_path[256];
        if (strncmp(raw_path, "/disk/", 6) == 0) {
            strncpy(vfs_path, raw_path, 255);
        } else {
            strcpy(vfs_path, "/disk/");
            if (raw_path[0] == '/') raw_path++;
            strncat(vfs_path, raw_path, 249);
        }
        vfs_path[255] = 0;
        int fd = vfs_open(vfs_path, 0);
        if (fd >= 0) {
            len = vfs_read(fd, (uint8_t*)buf, max_len - 1);
            if (len >= 0) buf[len] = 0;
            vfs_close(fd);
        }
    } else {
        print_serial("BROWSER: Unsupported protocol in import_css\n");
    }
    
    // 3. Resolve CSS variables & viewport units, then store in litehtml::string
    if (len > 0) {
        print_serial("BROWSER: import_css SUCCESS (loaded ");
        {
            char lbuf[16]; int val = len, li = 0;
            if (val == 0) lbuf[li++] = '0';
            else { char r[16]; int ri = 0; while (val) { r[ri++] = '0' + (val % 10); val /= 10; } while (ri) lbuf[li++] = r[--ri]; }
            lbuf[li] = 0;
            print_serial(lbuf);
        }
        print_serial(" bytes CSS, resolving modern CSS...)\n");
        std::string raw_css(buf, len);
        std::string resolved = resolve_modern_css(raw_css, m_viewport.width, m_viewport.height);
        text.assign(resolved.data(), resolved.length());
    } else if (len == -301 && strncmp(buf, "REDIRECT:", 9) == 0) {
        static int s_import_css_depth = 0;
        litehtml::string redir_url = buf + 9;
        kfree(buf);
        if (s_import_css_depth < 5) {
            s_import_css_depth++;
            import_css(text, redir_url, baseurl);
            s_import_css_depth--;
        }
        return;
    } else {
        print_serial("BROWSER: CSS fetch failed or empty\n");
    }
    
    kfree(buf);
}

void browser_container::set_clip(const litehtml::position& pos, const litehtml::border_radiuses& bdr_radius) {
    (void)pos;
    (void)bdr_radius;
}

void browser_container::del_clip() {
}

void browser_container::get_viewport(litehtml::position& viewport) const {
    viewport = m_viewport;
}

litehtml::element::ptr browser_container::create_element(const char* tag_name, const litehtml::string_map& attributes, const std::shared_ptr<litehtml::document>& doc) {
    return 0;
}

void browser_container::get_media_features(litehtml::media_features& media) const {
    litehtml::position client;
    get_viewport(client);
    media.type = litehtml::media_type_screen;
    media.width = client.width;
    media.height = client.height;
    media.device_width = 1024;
    media.device_height = 768;
    media.color = 8;
    media.monochrome = 0;
    media.color_index = 256;
    media.resolution = 96;
}

void browser_container::get_language(litehtml::string& language, litehtml::string& culture) const {
    language = "en";
    culture = "US";
}

void browser_container::set_client_rect(int width, int height) {
    m_viewport.width = width;
    m_viewport.height = height;
}

// ============================================================================
// C Bridge for browser.c
// ============================================================================

struct browser_engine_state {
    browser_container* container;
    std::shared_ptr<litehtml::document> document;
};

static browser_engine_state* current_browser_state = nullptr;

extern "C" {

void* browser_engine_create(int width, int height) {
    browser_engine_state* state = new browser_engine_state();
    state->container = new browser_container();
    state->container->set_client_rect(width, height);
    return state;
}

void browser_engine_destroy(void* engine) {
    if (!engine) return;
    browser_engine_state* state = (browser_engine_state*)engine;
    if (current_browser_state == state) current_browser_state = nullptr;
    state->document = nullptr;
    delete state->container;
    delete state;
}

static std::string s_enhanced_master_css;

static const char* get_master_css(const char* user_master_css) {
    if (user_master_css) return user_master_css;
    if (s_enhanced_master_css.empty()) {
        s_enhanced_master_css = litehtml::master_css;
        s_enhanced_master_css += 
            "\n/* HTML5 Semantic Block Elements */\n"
            "header, nav, section, article, aside, footer, main, figure, figcaption, address { display: block; }\n"
            "figure { margin: 1em 40px; }\n"
            "figcaption { font-size: 0.9em; }\n"
            "small { font-size: 0.8em; }\n"
            "sub { font-size: 0.8em; vertical-align: sub; }\n"
            "sup { font-size: 0.8em; vertical-align: super; }\n"
            "svg { max-width: 100%; height: auto; }\n"
            "svg.pointer-lines-svg { display: none; }\n"
            "img { max-width: 100%; height: auto; }\n"
            "/* Clutter and Overlap Reduction for Complex Portals (Wikipedia, etc.) */\n"
            "#p-lang, .interlanguage-link, .vector-menu-portal, #mw-panel, #mw-navigation, "
            ".mw-jump-link, .noprint, .other-languages, .lang-list-button, .uls-menu, "
            ".mw-editsection, #siteNotice, .vector-header, .mw-portlet-lang { display: none; }\n"
            "/* Hide non-rendered JS artifacts */\n"
            "#cursorTrailCanvas, .custom-cursor, .custom-cursor-glow, "
            ".scroll-progress-track, .mobile-nav, .mobile-menu-toggle, .theme-select-dropdown { display: none !important; }\n"
            "/* Global Body default styles */\n"
            "body { background-color: #ede8f5; color: #2d2540; font-family: 'Plus Jakarta Sans', Arial, sans-serif; margin: 0; padding: 0; }\n"
            "/* Navbar */\n"
            ".navbar { display: block !important; width: 100% !important; padding: 14px 28px !important; background: rgba(255, 255, 255, 0.88) !important; border-bottom: 1px solid rgba(108, 92, 150, 0.18) !important; box-sizing: border-box !important; position: static !important; }\n"
            ".logo { display: inline-block !important; vertical-align: middle !important; margin-right: 36px !important; }\n"
            ".logo-text { font-size: 26px !important; font-weight: 800 !important; color: #2d2540 !important; letter-spacing: -1px !important; }\n"
            ".logo-text span { color: #74c043 !important; font-weight: 800 !important; }\n"
            ".nav-container { display: inline-block !important; vertical-align: middle !important; }\n"
            ".nav-link { display: inline-block !important; font-size: 15px !important; font-weight: 600 !important; color: #5c5175 !important; margin: 0 14px !important; text-decoration: none !important; }\n"
            ".nav-link.active, .nav-link:hover { color: #2d2540 !important; border-bottom: 2px solid #74c043 !important; }\n"
            ".nav-actions { display: inline-block !important; float: right !important; vertical-align: middle !important; }\n"
            ".btn-cta { display: inline-block !important; background-color: #74c043 !important; color: #ffffff !important; padding: 8px 22px !important; border-radius: 20px !important; font-size: 14px !important; font-weight: 700 !important; text-decoration: none !important; box-shadow: 0 3px 12px rgba(116, 192, 67, 0.35) !important; }\n"
            "/* Hero Section */\n"
            ".hero-section { position: relative !important; display: block !important; width: 100% !important; min-height: 540px !important; padding: 60px 20px 50px 20px !important; text-align: center !important; background-color: #ede8f5 !important; overflow: hidden !important; box-sizing: border-box !important; }\n"
            ".hero-bg-grid { position: absolute !important; top: 0 !important; left: 0 !important; width: 100% !important; height: 100% !important; background-image: linear-gradient(to right, rgba(108, 92, 150, 0.07) 1px, transparent 1px), linear-gradient(to bottom, rgba(108, 92, 150, 0.07) 1px, transparent 1px) !important; background-size: 40px 40px !important; z-index: 1 !important; pointer-events: none !important; }\n"
            ".hero-glow-orb { position: absolute !important; border-radius: 50% !important; pointer-events: none !important; opacity: 0.25 !important; z-index: 1 !important; }\n"
            ".orb-1 { width: 350px !important; height: 350px !important; background: radial-gradient(circle, #74c043 0%, rgba(116, 192, 67, 0) 70%) !important; top: 5% !important; left: -5% !important; }\n"
            ".orb-2 { width: 300px !important; height: 300px !important; background: radial-gradient(circle, #c06080 0%, rgba(192, 96, 128, 0) 70%) !important; bottom: 5% !important; right: -5% !important; }\n"
            ".hero-content { position: relative !important; display: block !important; width: 100% !important; max-width: 820px !important; margin: 0 auto !important; text-align: center !important; z-index: 10 !important; }\n"
            ".hero-title-container { display: block !important; text-align: center !important; margin: 0 auto 10px auto !important; }\n"
            ".hero-title { display: block !important; text-align: center !important; font-size: 68px !important; font-weight: 900 !important; line-height: 1.15 !important; color: #2d2540 !important; margin: 0 auto !important; letter-spacing: -1.5px !important; opacity: 1 !important; visibility: visible !important; }\n"
            ".letter-interactive { display: inline !important; color: #2d2540 !important; opacity: 1 !important; visibility: visible !important; }\n"
            ".letter-space { display: inline !important; }\n"
            ".cursor-blink { display: inline !important; color: #74c043 !important; font-weight: 800 !important; opacity: 1 !important; visibility: visible !important; }\n"
            ".hero-subtitle { display: block !important; text-align: center !important; font-size: 20px !important; font-weight: 500 !important; color: #5c5175 !important; margin: 8px auto 26px auto !important; letter-spacing: 0.5px !important; opacity: 1 !important; visibility: visible !important; }\n"
            ".hero-btns { display: block !important; text-align: center !important; margin: 20px auto !important; opacity: 1 !important; visibility: visible !important; }\n"
            ".btn-primary { display: inline-block !important; background-color: #74c043 !important; color: #ffffff !important; padding: 13px 28px !important; border-radius: 26px !important; font-weight: 700 !important; font-size: 15px !important; margin: 0 10px !important; text-decoration: none !important; box-shadow: 0 6px 18px rgba(116, 192, 67, 0.35) !important; border: 1px solid #74c043 !important; }\n"
            ".btn-secondary { display: inline-block !important; background-color: rgba(255, 255, 255, 0.9) !important; color: #2d2540 !important; padding: 13px 28px !important; border-radius: 26px !important; font-weight: 700 !important; font-size: 15px !important; margin: 0 10px !important; text-decoration: none !important; border: 1px solid rgba(108, 92, 150, 0.25) !important; box-shadow: 0 3px 10px rgba(108, 92, 150, 0.1) !important; }\n"
            "/* Callout Cards */\n"
            ".callout-card { position: absolute !important; width: 250px !important; z-index: 15 !important; background: rgba(255, 255, 255, 0.92) !important; border: 1px solid rgba(108, 92, 150, 0.18) !important; border-radius: 16px !important; padding: 18px 20px !important; box-shadow: 0 8px 24px rgba(108, 92, 150, 0.12) !important; text-align: left !important; opacity: 1 !important; visibility: visible !important; }\n"
            "#callout-64bit { top: 12% !important; left: 4% !important; }\n"
            "#callout-animations { bottom: 10% !important; right: 4% !important; }\n"
            ".card-tag { display: inline-block !important; font-size: 10px !important; font-weight: 700 !important; text-transform: uppercase !important; letter-spacing: 1px !important; color: #65a30d !important; background: rgba(116, 192, 67, 0.18) !important; padding: 3px 8px !important; border-radius: 5px !important; margin-bottom: 8px !important; }\n"
            ".callout-card h3 { font-size: 16px !important; font-weight: 700 !important; color: #2d2540 !important; margin-bottom: 6px !important; }\n"
            ".callout-card p { font-size: 12.5px !important; color: #5c5175 !important; line-height: 1.45 !important; }\n"
            "/* Pointer Lines & SVGs */\n"
            ".pointer-lines-svg { position: absolute !important; top: 0 !important; left: 0 !important; width: 100% !important; height: 100% !important; pointer-events: none !important; z-index: 5 !important; }\n"
            ".pointer-line { fill: none !important; stroke: #74c043 !important; stroke-width: 2 !important; stroke-dasharray: 6 4 !important; }\n"
            "/* Bottom indicators */\n"
            ".scroll-indicator { position: absolute !important; bottom: 14px !important; left: 50% !important; font-size: 11px !important; font-weight: 700 !important; color: #5c5175 !important; text-transform: uppercase !important; letter-spacing: 1.5px !important; opacity: 0.8 !important; display: block !important; }\n"
            ".bottom-right-tag { position: absolute !important; bottom: 18px !important; right: 35px !important; font-size: 12px !important; font-weight: 800 !important; color: #8a80a0 !important; letter-spacing: 3px !important; text-transform: uppercase !important; display: block !important; }\n"
            ".binary-stream-container { position: absolute !important; bottom: 0 !important; left: 0 !important; opacity: 0.3 !important; pointer-events: none !important; display: block !important; }\n"
            ".binary-text { fill: #8a80a0 !important; font-size: 13px !important; font-family: monospace !important; }\n"
            "/* Features Section */\n"
            ".features-section { display: block !important; width: 100% !important; padding: 50px 24px !important; background-color: #ede8f5 !important; box-sizing: border-box !important; }\n"
            ".container { display: block !important; width: 100% !important; max-width: 960px !important; margin: 0 auto !important; }\n"
            ".section-header { display: block !important; text-align: center !important; margin-bottom: 30px !important; }\n"
            ".section-title { display: block !important; font-size: 32px !important; font-weight: 800 !important; text-align: center !important; color: #2d2540 !important; margin-bottom: 10px !important; }\n"
            ".section-subtitle { display: block !important; font-size: 16px !important; color: #5c5175 !important; text-align: center !important; }\n"
            ".badge-wrapper { display: inline-block !important; }\n"
            ".starburst-badge { display: inline-block !important; width: 48px !important; height: 48px !important; }\n"
            ".bento-grid { display: block !important; }\n"
            ".bento-card { display: block !important; margin-bottom: 20px !important; padding: 22px !important; border: 1px solid rgba(108, 92, 150, 0.18) !important; background-color: #ffffff !important; border-radius: 16px !important; box-shadow: 0 4px 16px rgba(108, 92, 150, 0.08) !important; }\n"
            ".bento-header { display: block !important; margin-bottom: 10px !important; }\n"
            ".bento-header h3 { display: inline !important; font-size: 18px !important; font-weight: 700 !important; color: #2d2540 !important; }\n"
            ".bento-desc { display: block !important; font-size: 14px !important; color: #5c5175 !important; margin-top: 8px !important; }\n"
            ".card-icon { display: inline !important; margin-right: 8px !important; }\n"
            "/* Simulator section */\n"
            ".simulator-section { display: block !important; width: 100% !important; padding: 40px 20px !important; background-color: #ede8f5 !important; }\n"
            ".container-fluid { display: block !important; width: 100% !important; }\n";
    }
    return s_enhanced_master_css.c_str();
}

void browser_engine_set_base_url(void* engine, const char* base_url) {
    if (!engine) return;
    browser_engine_state* state = (browser_engine_state*)engine;
    if (state->container) {
        state->container->set_base_url(base_url);
    }
}

void browser_engine_load_html(void* engine, const char* html, const char* base_url, const char* master_css) {
    if (!engine) return;
    browser_engine_state* state = (browser_engine_state*)engine;
    current_browser_state = state;
    
    if (state->container) {
        state->container->set_base_url(base_url);
    }
    
    const char* css_to_use = get_master_css(master_css);
    
    extern void print_serial(const char*);
    print_serial("BROWSER_CPP: Calling createFromString with base_url=");
    if (base_url) print_serial(base_url);
    print_serial("\n");
    litehtml::string_id_enable_debug();

    litehtml::position vp;
    state->container->get_viewport(vp);
    int vw = vp.width > 0 ? vp.width : 980;
    int vh = vp.height > 0 ? vp.height : 650;

    std::string processed_html = preprocess_html_modern_css(html, vw, vh);
    state->document = litehtml::document::createFromString(processed_html.c_str(), state->container, css_to_use);
    print_serial("BROWSER_CPP: createFromString SUCCESS.\n");
}

void browser_engine_render(void* engine, int width) {
    if (!engine) return;
    browser_engine_state* state = (browser_engine_state*)engine;
    if (state->document) {
        state->document->render(width);
    }
}

void browser_engine_draw(void* engine, void* window_ptr, int x, int y, int clip_x, int clip_y, int clip_w, int clip_h) {
    if (!engine) return;
    browser_engine_state* state = (browser_engine_state*)engine;
    if (state->document) {
        litehtml::position clip(clip_x, clip_y, clip_w, clip_h);
        state->document->draw((litehtml::uint_ptr)window_ptr, x, y, &clip);
    }
}

int browser_engine_get_height(void* engine) {
    if (!engine) return 0;
    browser_engine_state* state = (browser_engine_state*)engine;
    if (state->document) {
        return state->document->height();
    }
    return 0;
}

int browser_engine_get_width(void* engine) {
    if (!engine) return 0;
    browser_engine_state* state = (browser_engine_state*)engine;
    if (state->document) {
        return state->document->width();
    }
    return 0;
}

}

extern "C" {
    void js_execute(const char* source);
    extern int layout_dirty;
}

static void execute_scripts_recursive(litehtml::element::ptr node) {
    if (!node) return;
    if (strcmp(node->get_tagName(), "script") == 0) {
        print_serial("SCRIPTS: Found <script> tag\n");
        const char* src = node->get_attr("src", nullptr);
        if (src && src[0]) {
            print_serial("SCRIPTS: External src=");
            print_serial(src);
            print_serial("\n");
            std::string base = current_browser_state->container->get_base_url();
            std::string full_url = resolve_url(src, base);
            
            if (is_ad_tracker_domain(full_url.c_str())) {
                print_serial("ADBLOCK: Dropped ad/tracker script: ");
                print_serial(full_url.c_str());
                print_serial("\n");
                return;
            }
            
            int max_len = 256 * 1024;
            char* buf = (char*)kmalloc(max_len);
            if (buf) {
                int len = 0;
                if (full_url.find("https://") == 0) len = https_get(full_url.c_str(), buf, max_len);
                else if (full_url.find("http://") == 0) len = http_get(full_url.c_str(), buf, max_len);
                
                if (len > 0) {
                    buf[len] = 0;
                    js_execute(buf);
                }
                kfree(buf);
            }
        } else {
            litehtml::string text;
            node->get_text(text);
            print_serial("SCRIPTS: Inline script length=");
            {
                char lbuf[16]; int len = (int)text.length(); int li = 0;
                if (len == 0) { lbuf[li++] = '0'; } else { char r[16]; int ri = 0; while(len) { r[ri++] = '0'+(len%10); len/=10; } while(ri) lbuf[li++] = r[--ri]; }
                lbuf[li] = 0;
                print_serial(lbuf);
            }
            print_serial("\n");
            if (!text.empty()) {
                // Print first 200 chars of script for debugging
                print_serial("SCRIPTS: Content='");
                if (text.length() > 200) {
                    print_serial(text.substr(0, 200).c_str());
                    print_serial("...");
                } else {
                    print_serial(text.c_str());
                }
                print_serial("'\n");
                js_execute(text.c_str());
                print_serial("SCRIPTS: js_execute returned\n");
            } else {
                print_serial("SCRIPTS: WARNING - script tag has empty content!\n");
            }
        }
    }
    for (auto& child : node->children()) {
        execute_scripts_recursive(child);
    }
}

extern "C" {

void js_fire_domcontentloaded(void);

void jsbridge_execute_scripts() {
    if (current_browser_state && current_browser_state->document) {
        execute_scripts_recursive(current_browser_state->document->root());
        js_fire_domcontentloaded();
    }
}

void* jsbridge_get_element_by_id(const char* id) {
    if (!current_browser_state || !current_browser_state->document || !id) return nullptr;
    litehtml::string selector = litehtml::string("#") + id;
    litehtml::element::ptr el = current_browser_state->document->root()->select_one(selector);
    return el.get();
}

void* jsbridge_query_selector(void* node, const char* selector) {
    if (!selector || !current_browser_state || !current_browser_state->document) return nullptr;
    litehtml::element::ptr root_node = node ? ((litehtml::element*)node)->shared_from_this() : current_browser_state->document->root();
    if (!root_node) return nullptr;
    litehtml::element::ptr el = root_node->select_one(selector);
    return el.get();
}

// Global buffer for storing array of pointers returned by querySelectorAll
static void* g_qsa_results[256];
int jsbridge_query_selector_all(void* node, const char* selector, void*** out_results) {
    if (!selector || !current_browser_state || !current_browser_state->document) return 0;
    litehtml::element::ptr root_node = node ? ((litehtml::element*)node)->shared_from_this() : current_browser_state->document->root();
    if (!root_node) return 0;
    
    litehtml::elements_list list = root_node->select_all(litehtml::string(selector));
    
    int count = 0;
    for (auto& el : list) {
        if (count >= 256) break;
        g_qsa_results[count++] = el.get();
    }
    *out_results = g_qsa_results;
    return count;
}

const char* jsbridge_get_tag_name(void* node) {
    if (!node) return "";
    return ((litehtml::element*)node)->get_tagName();
}

static litehtml::string g_text_content_buf;
const char* jsbridge_get_text_content(void* node) {
    if (!node) return "";
    g_text_content_buf.clear();
    ((litehtml::element*)node)->get_text(g_text_content_buf);
    return g_text_content_buf.c_str();
}

void jsbridge_set_text_content(void* node, const char* text) {
    if (!node || !current_browser_state || !current_browser_state->document) return;
    litehtml::element* el = (litehtml::element*)node;
    el->clearRecursive();
    if (text && text[0]) {
        current_browser_state->document->append_children_from_string(*el, text, true);
    }
    layout_dirty = 1;
}

void jsbridge_set_inner_html(void* node, const char* html) {
    // In litehtml append_children_from_string parses HTML.
    jsbridge_set_text_content(node, html);
}

void* jsbridge_retain_node(void* raw_ptr) {
    if (!raw_ptr) return nullptr;
    litehtml::element* el = (litehtml::element*)raw_ptr;
    auto* sp = new std::shared_ptr<litehtml::element>(el->shared_from_this());
    return sp;
}

void jsbridge_release_node(void* handle) {
    if (!handle) return;
    auto* sp = (std::shared_ptr<litehtml::element>*)handle;
    delete sp;
}

void jsbridge_add_class(void* node, const char* cls) {
    if (!node || !cls) return;
    ((litehtml::element*)node)->set_class(cls, true);
    if (current_browser_state && current_browser_state->document) current_browser_state->document->force_styles_update();
    layout_dirty = 1;
}

void jsbridge_remove_class(void* node, const char* cls) {
    if (!node || !cls) return;
    ((litehtml::element*)node)->set_class(cls, false);
    if (current_browser_state && current_browser_state->document) current_browser_state->document->force_styles_update();
    layout_dirty = 1;
}

int jsbridge_has_class(void* node, const char* cls) {
    if (!node || !cls) return 0;
    litehtml::string selector = litehtml::string(".") + cls;
    return ((litehtml::element*)node)->select(selector) ? 1 : 0;
}

void jsbridge_toggle_class(void* node, const char* cls) {
    if (!node || !cls) return;
    int has = jsbridge_has_class(node, cls);
    ((litehtml::element*)node)->set_class(cls, !has);
    if (current_browser_state && current_browser_state->document) current_browser_state->document->force_styles_update();
    layout_dirty = 1;
}

const char* jsbridge_get_attribute(void* node, const char* name) {
    if (!node || !name) return "";
    return ((litehtml::element*)node)->get_attr(name, "");
}

void jsbridge_set_attribute(void* node, const char* name, const char* val) {
    if (!node || !name) return;
    ((litehtml::element*)node)->set_attr(name, val ? val : "");
    if (current_browser_state && current_browser_state->document) current_browser_state->document->force_styles_update();
    layout_dirty = 1;
}

static litehtml::string g_dataset_buf;
const char* jsbridge_get_dataset_attr(void* node, const char* key) {
    if (!node || !key) return "";
    litehtml::string attr_name = "data-";
    attr_name += key;
    return ((litehtml::element*)node)->get_attr(attr_name.c_str(), "");
}

static litehtml::string g_style_buf;
const char* jsbridge_get_style_property(void* node, const char* prop) {
    if (!node || !prop) return "";
    const char* style_str = ((litehtml::element*)node)->get_attr("style", "");
    if (!style_str || !style_str[0]) return "";
    const char* p = strstr(style_str, prop);
    if (!p) return "";
    p += strlen(prop);
    while (*p == ' ' || *p == ':') p++;
    const char* end = strchr(p, ';');
    if (!end) end = p + strlen(p);
    g_style_buf.assign(p, end - p);
    while (!g_style_buf.empty() && (g_style_buf.back() == ' ' || g_style_buf.back() == '\t')) g_style_buf.pop_back();
    return g_style_buf.c_str();
}

void jsbridge_set_style_property(void* node, const char* prop, const char* val) {
    if (!node || !prop) return;
    litehtml::element* el = (litehtml::element*)node;
    const char* old_style = el->get_attr("style", "");
    std::string new_style = old_style ? old_style : "";
    if (!new_style.empty() && new_style.back() != ';') new_style += "; ";
    new_style += prop;
    new_style += ": ";
    new_style += (val ? val : "");
    new_style += ";";
    el->set_attr("style", new_style.c_str());
    if (current_browser_state && current_browser_state->document) current_browser_state->document->force_styles_update();
    layout_dirty = 1;
}

void* jsbridge_get_document_element() {
    if (current_browser_state && current_browser_state->document) {
        auto root = current_browser_state->document->root();
        return root ? root.get() : nullptr;
    }
    return nullptr;
}

void* jsbridge_get_body() {
    if (current_browser_state && current_browser_state->document) {
        auto root = current_browser_state->document->root();
        if (root) {
            auto b = root->select_one("body");
            if (b) return b.get();
            return root.get();
        }
    }
    return nullptr;
}

void* jsbridge_get_parent(void* node) {
    if (!node) return nullptr;
    litehtml::element* el = (litehtml::element*)node;
    litehtml::element::ptr p = el->parent();
    return p ? p.get() : nullptr;
}

int jsbridge_get_children(void* node, void*** out_children) {
    if (!node) return 0;
    litehtml::element* el = (litehtml::element*)node;
    int count = 0;
    for (auto& ch : el->children()) {
        if (count >= 256) break;
        g_qsa_results[count++] = ch.get();
    }
    *out_children = g_qsa_results;
    return count;
}

void* jsbridge_closest(void* node, const char* selector) {
    if (!node || !selector || !current_browser_state || !current_browser_state->document) return nullptr;
    litehtml::element* el = (litehtml::element*)node;
    litehtml::string sel(selector);
    while (el) {
        if (el->select(sel)) {
            return el;
        }
        auto p = el->parent();
        el = p ? p.get() : nullptr;
    }
    return nullptr;
}

int jsbridge_contains(void* parent_node, void* child_node) {
    if (!parent_node || !child_node) return 0;
    if (parent_node == child_node) return 1;
    litehtml::element* p = (litehtml::element*)parent_node;
    litehtml::element* c = (litehtml::element*)child_node;
    while (c) {
        if (c == p) return 1;
        auto parent = c->parent();
        c = parent ? parent.get() : nullptr;
    }
    return 0;
}

void* jsbridge_create_element(const char* tag_name) {
    if (!current_browser_state || !current_browser_state->document || !tag_name) return nullptr;
    litehtml::string_map attrs;
    litehtml::element::ptr el = current_browser_state->document->create_element(tag_name, attrs);
    if (!el) return nullptr;
    jsbridge_retain_node(el.get());
    return el.get();
}

void jsbridge_append_child(void* parent_node, void* child_node) {
    if (!parent_node || !child_node || !current_browser_state || !current_browser_state->document) return;
    litehtml::element* p = (litehtml::element*)parent_node;
    litehtml::element* c = (litehtml::element*)child_node;
    p->appendChild(c->shared_from_this());
    c->compute_styles();
    current_browser_state->document->force_styles_update();
    layout_dirty = 1;
}

void jsbridge_remove_child(void* parent_node, void* child_node) {
    if (!parent_node || !child_node || !current_browser_state || !current_browser_state->document) return;
    litehtml::element* c = (litehtml::element*)child_node;
    litehtml::html_tag* p = (litehtml::html_tag*)parent_node;
    p->children().remove(c->shared_from_this());
    current_browser_state->document->force_styles_update();
    layout_dirty = 1;
}

void jsbridge_remove_element(void* node) {
    if (!node || !current_browser_state || !current_browser_state->document) return;
    litehtml::element* el = (litehtml::element*)node;
    auto p = el->parent();
    if (p) {
        litehtml::html_tag* pt = (litehtml::html_tag*)p.get();
        pt->children().remove(el->shared_from_this());
        current_browser_state->document->force_styles_update();
        layout_dirty = 1;
    }
}

void jsbridge_get_bounding_client_rect(void* node, int* x, int* y, int* w, int* h) {
    if (!node || !x || !y || !w || !h) {
        if (x) *x = 0;
        if (y) *y = 0;
        if (w) *w = 0;
        if (h) *h = 0;
        return;
    }
    litehtml::element* el = (litehtml::element*)node;
    litehtml::position pos = el->get_placement();
    *x = pos.x;
    *y = pos.y;
    *w = pos.width;
    *h = pos.height;
}

int jsbridge_get_viewport_width() {
    if (current_browser_state && current_browser_state->container) {
        litehtml::position pos;
        current_browser_state->container->get_viewport(pos);
        if (pos.width > 0) return pos.width;
    }
    return 1024;
}

int jsbridge_get_viewport_height() {
    if (current_browser_state && current_browser_state->container) {
        litehtml::position pos;
        current_browser_state->container->get_viewport(pos);
        if (pos.height > 0) return pos.height;
    }
    return 768;
}

// ============================================================================
// Phase 4: Click-to-JS Event Routing
// ============================================================================

extern "C" int js_dispatch_event(void* node, const char* event_type, int mx, int my);
extern "C" uint64_t get_timer_ms_hires(void);

static uint64_t s_last_click_time_ms = 0;
static void* s_last_click_elem = nullptr;

int browser_engine_on_mouse(void* engine, int doc_x, int doc_y) {
    if (!engine) return 0;
    browser_engine_state* state = (browser_engine_state*)engine;
    if (!state->document) return 0;
    litehtml::position::vector redraw_boxes;
    bool changed = state->document->on_mouse_over(doc_x, doc_y, doc_x, doc_y, redraw_boxes);
    js_dispatch_event(nullptr, "mousemove", doc_x, doc_y);
    return changed ? 1 : 0;
}

void browser_engine_on_click(void* engine, int doc_x, int doc_y) {
    if (!engine) return;
    browser_engine_state* state = (browser_engine_state*)engine;
    if (!state->document) return;

    // 1. Let litehtml update :hover / :active / handle <a> clicks internally
    litehtml::position::vector redraw_boxes;
    state->document->on_lbutton_down(doc_x, doc_y, doc_x, doc_y, redraw_boxes);
    state->document->on_lbutton_up(doc_x, doc_y, doc_x, doc_y, redraw_boxes);

    // 2. Hit-test to find the deepest element under the cursor
    auto root_ri = state->document->root_render();
    if (!root_ri) return;

    auto check = [](const std::shared_ptr<litehtml::render_item>&) { return true; };
    auto el = root_ri->get_element_by_point(doc_x, doc_y, doc_x, doc_y, check);
    if (!el) return;

    uint64_t now_ms = get_timer_ms_hires();
    bool is_dblclick = (el.get() == s_last_click_elem) && (now_ms - s_last_click_time_ms < 500);
    s_last_click_elem = el.get();
    s_last_click_time_ms = now_ms;

    print_serial("BROWSER: Click on <");
    print_serial(el->get_tagName());
    if (is_dblclick) print_serial("> (DBLCLICK)\n");
    else print_serial(">\n");

    // 3. Fire "click" and optionally "dblclick", bubbling up through ancestors
    auto cur = el;
    int depth = 0;
    int stopped = 0;
    while (cur && depth < 16) {
        stopped = js_dispatch_event(cur.get(), "click", doc_x, doc_y);
        if (stopped) break;
        if (is_dblclick) {
            stopped = js_dispatch_event(cur.get(), "dblclick", doc_x, doc_y);
            if (stopped) break;
        }
        const char* tag = cur->get_tagName();
        if (strcmp(tag, "body") == 0 || strcmp(tag, "html") == 0) break;
        cur = cur->parent();
        depth++;
    }

    if (!stopped) {
        js_dispatch_event(nullptr, "click", doc_x, doc_y);
    }

    layout_dirty = 1;
}

} // extern "C"
