#ifndef PORTS_H
#define PORTS_H

#include <stdint.h>

void outb(uint16_t port, uint8_t val);
uint8_t inb(uint16_t port);
void outw(uint16_t port, uint16_t val);
uint16_t inw(uint16_t port);
void insw(uint16_t port, void* addr, uint32_t count);
void outsw(uint16_t port, const void* addr, uint32_t count);
void outl(uint16_t port, uint32_t val);
uint32_t inl(uint16_t port);

// Serial & Kernel Log (klog / dmesg)
void serial_init();
void write_serial(char c);
void print_serial(const char* str);
void klog_printf(const char *fmt, ...);
uint32_t klog_copy(char *out, uint32_t max_len);
uint32_t klog_copy_tail(char *out, uint32_t max_len, int max_lines,
                        const char *filter);
void klog_clear(void);
uint32_t klog_total_bytes(void);

#endif
