#ifndef PCI_H
#define PCI_H

#include <stdint.h>

#define PCI_CONFIG_ADDRESS 0xCF8
#define PCI_CONFIG_DATA 0xCFC

uint32_t pci_config_read_dword(uint8_t bus, uint8_t slot, uint8_t func,
                               uint8_t offset);
uint16_t pci_config_read_word(uint8_t bus, uint8_t slot, uint8_t func,
                              uint8_t offset);
uint8_t pci_config_read_byte(uint8_t bus, uint8_t slot, uint8_t func,
                             uint8_t offset);
void pci_config_write_byte(uint8_t bus, uint8_t slot, uint8_t func,
                           uint8_t offset, uint8_t value);
void pci_config_write_word(uint8_t bus, uint8_t slot, uint8_t func,
                           uint8_t offset, uint16_t value);
void pci_config_write_dword(uint8_t bus, uint8_t slot, uint8_t func,
                            uint8_t offset, uint32_t value);

void pci_init();

int pci_find_device(uint16_t vendor, uint16_t device, uint8_t *bus_out,
                    uint8_t *slot_out, uint8_t *func_out);

int pci_decode_bar(uint8_t bus, uint8_t slot, uint8_t func, uint8_t bar_idx,
                   uint64_t *base_out, int *is_io_out, int *is_64_out);
uint64_t pci_probe_bar_size(uint8_t bus, uint8_t slot, uint8_t func,
                            uint8_t bar_idx);
int pci_find_capability(uint8_t bus, uint8_t slot, uint8_t func,
                        uint8_t cap_id, uint8_t *offset_out);
void pci_enable_bus_master(uint8_t bus, uint8_t slot, uint8_t func,
                           int enable_io, int enable_mem);

int rs_msi_enable(uint8_t bus, uint8_t slot, uint8_t func, uint8_t vector, uint8_t apic_id);

#endif
