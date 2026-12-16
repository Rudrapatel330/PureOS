#ifndef IOAPIC_RUST_H
#define IOAPIC_RUST_H

#include <stdint.h>
#include <stdbool.h>

int rs_ioapic_init(uintptr_t base_virt_addr);
int rs_ioapic_route(uint8_t gsi, uint8_t vector, uint8_t apic_id, bool active_low, bool level_triggered);
int rs_ioapic_set_mask(uint8_t gsi, bool mask);

#endif
