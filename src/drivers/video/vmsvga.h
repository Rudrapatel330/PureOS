#ifndef VMSVGA_H
#define VMSVGA_H

#include <stdint.h>

void vmsvga_init(void);
void vmsvga_write_reg(uint32_t index, uint32_t value);
uint32_t vmsvga_read_reg(uint32_t index);

extern volatile uint32_t *vmsvga_fifo;
extern uint32_t vmsvga_fb_base;
extern uint16_t vmsvga_io_base;
extern int vmsvga_has_3d;

#endif /* VMSVGA_H */
