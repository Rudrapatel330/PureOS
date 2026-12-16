// i2c_hid.h - Intel Serial IO I2C & Microsoft I2C-HID Touchpad Driver
#ifndef I2C_HID_H
#define I2C_HID_H

#include <stdint.h>

#define MAX_I2C_HOSTS 8
typedef struct {
  uint8_t bus;
  uint8_t device;
  uint8_t function;
  uint64_t mmio_phys;
  uint32_t pci_id;
} pci_i2c_host_t;

void i2c_hid_pci_init(uint8_t bus, uint8_t device, uint8_t function, uint64_t mmio_phys);
void i2c_hid_acpi_init(uint64_t mmio_phys, uint8_t known_slave_addr, uint16_t desc_reg);
void i2c_hid_probe_host(pci_i2c_host_t *host, uint8_t known_slave_addr, uint16_t desc_reg);
void i2c_pci_wake_to_d0(uint8_t bus, uint8_t device, uint8_t function);
void i2c_hid_poll(void);
int i2c_hid_is_active(void);

extern volatile int g_i2c_touchpad_active;
extern volatile uint8_t g_i2c_touchpad_addr;
extern volatile uint16_t g_i2c_touchpad_vid;
extern volatile uint16_t g_i2c_touchpad_pid;
extern volatile uint32_t g_i2c_packet_count;
extern volatile uint32_t g_i2c_status_code;
extern volatile uint8_t g_i2c_poll_ok;
extern volatile uint16_t g_i2c_poll_len;
extern volatile uint16_t g_i2c_input_reg;

// Hardware & bus diagnostics for lockscreen and bootlog
extern volatile int g_i2c_controllers_found;
extern volatile uint32_t g_i2c_last_pci_bdf;
extern volatile uint32_t g_i2c_last_pci_id;
extern volatile uint32_t g_i2c_last_bar0;
extern volatile uint32_t g_i2c_comp_ver;
extern volatile uint8_t g_i2c_probe_ack;
extern volatile uint32_t g_i2c_last_abrt;

extern volatile uint32_t g_i2c_h0_bar;
extern volatile uint32_t g_i2c_h1_bar;
extern volatile uint8_t g_i2c_h0_ack;
extern volatile uint8_t g_i2c_h1_ack;
extern volatile uint32_t g_i2c_h0_abrt;
extern volatile uint32_t g_i2c_h1_abrt;

extern pci_i2c_host_t g_pci_i2c_hosts[MAX_I2C_HOSTS];
extern volatile int g_pci_i2c_host_count;
extern volatile uint16_t g_d21_vid;
extern volatile uint16_t g_d21_did;
extern volatile uint16_t g_d21_cls;
extern volatile uint32_t g_d21_bar;

#endif // I2C_HID_H
