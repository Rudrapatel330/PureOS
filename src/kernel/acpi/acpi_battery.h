#ifndef ACPI_BATTERY_H
#define ACPI_BATTERY_H

#include "../types.h"

typedef struct {
  int has_battery_device;   /* 1 if PNP0C0A exists in ACPI namespace */
  int present;              /* 1 if battery physically inserted (_STA & 0x10) */
  int ac_online;            /* 1 if AC adapter connected (_PSR or inferred) */
  int charging;             /* 1 if _BST state & 0x02 */
  int discharging;          /* 1 if _BST state & 0x01 */
  int critical;             /* 1 if _BST state & 0x04 */
  int full;                 /* 1 if charged and full */
  int percent;              /* 0..100, or -1 if unknown */
  uint32_t power_unit;      /* 0 = mWh/mW, 1 = mAh/mA */
  uint32_t design_capacity;
  uint32_t full_charge_capacity;
  uint32_t capacity_now;
  uint32_t rate_now;
  uint32_t voltage_now;
  uint64_t last_update_ms;
} acpi_battery_state_t;

void acpi_ec_init(void);
int acpi_ec_is_ready(void);

void acpi_battery_init(void);
void acpi_battery_poll(void);
void acpi_battery_force_refresh(void);
void acpi_battery_get_state(acpi_battery_state_t *out);

#endif // ACPI_BATTERY_H
