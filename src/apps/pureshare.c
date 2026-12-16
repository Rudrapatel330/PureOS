#include "../kernel/window.h"
#include "../kernel/string.h"
#include "../kernel/heap.h"
#include "../kernel/task.h"
#include "../net/net.h"
#include "../fs/fs.h"
#include "../fs/vfs.h"
#include "../lib/qrcodegen.h"
extern void print_serial(const char *);
extern int https_get(const char *url, char *response, int max_len);
extern int http_post(const char *url, const char *post_data, int post_len, const char *content_type, char *response, int max_len);
extern int ui_dirty;

static window_t *share_win = 0;
static char current_url[128] = {0};
static char pureshare_pin[16] = {0};
static char pureshare_status[64] = "Status: Idle";
static volatile int client_running = 0;
static volatile int client_active = 0;

static void pureshare_client_thread(void) {
    client_active = 1;
    print_serial("PURESHARE: Client thread started\n");
    // Wait for network
    while (net_cfg.ip == 0 && client_running) {
        __asm__ volatile("int $49");
    }
    if (!client_running) return;
    
    // Generate PIN from IP and ticks
    extern uint32_t get_timer_ticks(void);
    uint32_t seed = net_cfg.ip + get_timer_ticks();
    int pin = (seed % 9000) + 1000; // 1000 to 9999
    k_itoa(pin, pureshare_pin);
    
    // Build QR URL
    strcpy(current_url, "http://10.0.2.2:7860/?pin=");
    strcat(current_url, pureshare_pin);
    WIN_DIRTY(share_win);
    
    // Sync file list
    char *file_list = kmalloc(8192);
    if (file_list) file_list[0] = 0;
    FileInfo *files = kmalloc(sizeof(FileInfo) * FS_MAX_FILES);
    int count = fs_list_files("/", files, FS_MAX_FILES);
    for (int i = 0; i < count; i++) {
        if (!files[i].is_dir) {
            strcat(file_list, files[i].name);
            strcat(file_list, ",");
        }
    }
    
    char *url = kmalloc(512);
    char *resp = kmalloc(4096);
    
    if (!file_list || !files || !url || !resp) {
        if (file_list) kfree(file_list);
        if (files) kfree(files);
        if (url) kfree(url);
        if (resp) kfree(resp);
        client_active = 0;
        return;
    }
    
    strcpy(url, "http://10.0.2.2:7860/sync_files/");
    strcat(url, pureshare_pin);
    print_serial("PURESHARE: Doing initial HTTP POST\n");
    http_post(url, file_list, strlen(file_list), "text/plain", resp, 4096);
    print_serial("PURESHARE: Initial HTTP POST finished\n");
    
    // Polling loop
    while (client_running) {
        // Sleep for ~2 seconds
        uint32_t start = get_timer_ticks();
        while (get_timer_ticks() - start < 2000 && client_running) {
            __asm__ volatile("int $49");
        }
        if (!client_running) break;
        
        strcpy(url, "http://10.0.2.2:7860/poll_for_os/");
        strcat(url, pureshare_pin);
        
        print_serial("PURESHARE: Polling HTTP GET\n");
        int n = http_get(url, resp, 4096);
        print_serial("PURESHARE: Polling finished\n");
        if (n > 0) {
            if (strncmp(resp, "UPLOAD:", 7) == 0) {
                char *filename = resp + 7;
                char path[128] = "/";
                strcat(path, filename);
                
                strcpy(pureshare_status, "Status: Uploading to Phone...");
                WIN_DIRTY(share_win);
                
                uint8_t *file_buf = kmalloc(5 * 1024 * 1024);
                if (file_buf) {
                    int file_sz = fs_read(path, file_buf);
                    if (file_sz > 0) {
                        strcpy(url, "http://10.0.2.2:7860/upload_from_os/");
                        strcat(url, pureshare_pin);
                        strcat(url, "?filename=");
                        strcat(url, filename);
                        http_post(url, (const char*)file_buf, file_sz, "application/octet-stream", resp, 4096);
                    }
                    kfree(file_buf);
                }
                strcpy(pureshare_status, "Status: Idle");
                WIN_DIRTY(share_win);
              } else if (strncmp(resp, "DOWNLOAD:", 9) == 0) {
                char *filename = resp + 9;
                
                // Construct the path where it will be saved
                fs_mkdir("/DOWNLOAD"); // Ensure directory exists
                char path[128] = "/DOWNLOAD/";
                strcat(path, filename);
                
                strcpy(pureshare_status, "Status: Downloading from Phone...");
                WIN_DIRTY(share_win);
                
                strcpy(url, "http://10.0.2.2:7860/download_to_os/");
                strcat(url, pureshare_pin);
                strcat(url, "/");
                strcat(url, filename);
                
                uint8_t *file_buf = kmalloc(5 * 1024 * 1024);
                if (file_buf) {
                    int file_sz = http_get(url, (char*)file_buf, 5 * 1024 * 1024);
                    if (file_sz > 0) {
                        vfs_create_file(path, 0777);
                        int fd = vfs_open(path, O_WRONLY | O_TRUNC);
                        if (fd >= 0) {
                            vfs_write(fd, file_buf, file_sz);
                            vfs_close(fd);
                            
                            // Delete from server
                            strcpy(url, "http://10.0.2.2:7860/delete_to_os/");
                            strcat(url, pureshare_pin);
                            strcat(url, "/");
                            strcat(url, filename);
                            http_get(url, resp, 4096);
                            
                            WIN_DIRTY(share_win);
                        } else {
                            // Fallback if VFS fd open fails but we created it
                            fs_write(path, file_buf, file_sz);
                            
                            strcpy(url, "http://10.0.2.2:7860/delete_to_os/");
                            strcat(url, pureshare_pin);
                            strcat(url, "/");
                            strcat(url, filename);
                            http_get(url, resp, 4096);
                            WIN_DIRTY(share_win);
                        }
                    }
                    kfree(file_buf);
                }
            }
        }
    }
    kfree(file_list);
    kfree(files);
    kfree(url);
    kfree(resp);
    client_active = 0;
}

static void pureshare_draw(window_t *win) {
    // Modern Light Gray Background
    winmgr_fill_rect(win, 0, 0, win->width, win->height, 0xFFF0F4F8);
    
    // Top Header (Blue)
    winmgr_fill_rect(win, 0, 0, win->width, 40, 0xFF3B82F6);
    winmgr_draw_text(win, 130, 16, "PureShare", 0xFFFFFFFF);
    
    if (net_cfg.ip == 0) {
        winmgr_draw_text(win, 20, 60, "Waiting for Network (DHCP)...", 0xFF000000);
        return;
    }
    
    if (pureshare_pin[0] == '\0') {
        winmgr_draw_text(win, 20, 60, "Connecting to Cloud...", 0xFF000000);
        return;
    }

    winmgr_draw_text(win, 20, 60, "Your Secure PIN:", 0xFF64748B);
    winmgr_draw_text(win, 135, 60, pureshare_pin, 0xFF0F172A);
    
    winmgr_draw_text(win, 20, 85, pureshare_status, 0xFF10B981);
    winmgr_draw_text(win, 20, 115, "Scan to open on your phone:", 0xFF64748B);

    // Generate QR Code with QEMU host / server IP (replace with your host IP)
    char host_url[128] = "http://10.0.2.2:7860/?pin=";
    strcat(host_url, pureshare_pin);
    
    uint8_t qrcode[qrcodegen_BUFFER_LEN_MAX];
    uint8_t tempBuffer[qrcodegen_BUFFER_LEN_MAX];
    bool ok = qrcodegen_encodeText(host_url, tempBuffer, qrcode, qrcodegen_Ecc_LOW,
        qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true);
        
    if (ok) {
        int size = qrcodegen_getSize(qrcode);
        int scale = 4; // Slightly smaller to fit progress bar
        int offset_x = (win->width - (size * scale)) / 2;
        int offset_y = 140;
        
        // Draw white background card for QR code
        winmgr_fill_rect(win, offset_x - 10, offset_y - 10, size * scale + 20, size * scale + 20, 0xFFFFFFFF);
        
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) {
                if (qrcodegen_getModule(qrcode, x, y)) {
                    winmgr_fill_rect(win, offset_x + x * scale, offset_y + y * scale, scale, scale, 0xFF0F172A);
                }
            }
        }
    }
    
    extern int http_download_progress;
    extern int http_download_total;
    
    if (strncmp(pureshare_status, "Status: Uploading", 17) == 0 ||
        strncmp(pureshare_status, "Status: Downloading", 19) == 0) {
        
        // Draw progress bar below QR code
        int bar_y = 290;
        winmgr_draw_text(win, 20, bar_y - 20, "Transfer in progress...", 0xFF3B82F6);
        winmgr_fill_rect(win, 20, bar_y, 310, 20, 0xFFE2E8F0); // Gray background
        
        if (http_download_total > 0) {
            int w = (http_download_progress * 310) / http_download_total;
            if (w > 310) w = 310;
            if (w < 0) w = 0;
            winmgr_fill_rect(win, 20, bar_y, w, 20, 0xFF3B82F6); // Blue fill
            
            // Draw percentage text
            char pct_str[32];
            k_itoa((http_download_progress * 100) / http_download_total, pct_str);
            strcat(pct_str, "%");
            winmgr_draw_text(win, 160, bar_y + 3, pct_str, 0xFFFFFFFF);
        } else {
            // Indeterminate progress
            int w = (http_download_progress / 1024) % 310; // Simple moving block based on bytes
            winmgr_fill_rect(win, 20, bar_y, w, 20, 0xFF3B82F6);
            winmgr_draw_text(win, 140, bar_y + 3, "Syncing...", 0xFFFFFFFF);
        }
    }
    
    winmgr_draw_text(win, 20, 360, "Files automatically sync to /DOWNLOAD/", 0xFF94A3B8);
}

static void pureshare_on_close(window_t *win) {
    client_running = 0;
    share_win = 0;
}

void pureshare_init(void) {
    print_serial("PURESHARE: Init called\n");
    if (share_win) return; // Already running
    
    // Wait for old thread to die if we just closed it
    while (client_active) {
        __asm__ volatile("int $49");
    }
    
    share_win = winmgr_create_window(-1, -1, 350, 400, "PureShare");
    if (!share_win) return;
    winmgr_set_window_size_limits(share_win, 320, 360, 0, 0);
    print_serial("PURESHARE: Window created\n");
    
    share_win->draw = pureshare_draw;
    share_win->on_close = pureshare_on_close;
    share_win->bg_color = 0xFFFFFFFF;
    
    current_url[0] = '\0';
    pureshare_pin[0] = '\0';
    client_running = 1;
    
    create_task(pureshare_client_thread, "PureShare");
}
