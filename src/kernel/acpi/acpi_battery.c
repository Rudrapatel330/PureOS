#include "acpi_battery.h"
#include "acpi.h"
#include "../../drivers/bus/timer.h"
#include "../acpica_clean/source/include/acpi.h"
#include "../diag/bootlog.h"
#include "../string.h"

extern void print_serial(const char *s);
extern int screen_width;
extern int screen_height;
extern void compositor_invalidate_rect(int x, int y, int w, int h);

#define BAT_CACHE_TTL_MS 2000 /* Refresh _BST/_PSR every 2 seconds (Linux cache_time model) */
#define BAT_VAL_UNKNOWN  0xFFFFFFFFU

#define BAT_STATE_DISCHARGING 0x01
#define BAT_STATE_CHARGING    0x02
#define BAT_STATE_CRITICAL    0x04

static ACPI_HANDLE s_bat_handle = NULL;
static ACPI_HANDLE s_ac_handle = NULL;
static int s_initialized = 0;
static volatile int s_state_lock = 0;
static volatile int s_force_refresh = 1;
static uint64_t s_last_poll_ms = 0;
static acpi_battery_state_t s_bat_state = {0};

static inline void bat_lock(void) {
  while (__sync_lock_test_and_set(&s_state_lock, 1)) {
    __asm__ volatile("pause");
  }
}

static inline void bat_unlock(void) {
  __sync_lock_release(&s_state_lock);
}

static uint32_t pkg_get_u32(const ACPI_OBJECT *pkg, UINT32 idx, uint32_t def) {
  if (!pkg || pkg->Type != ACPI_TYPE_PACKAGE || idx >= pkg->Package.Count)
    return def;
  const ACPI_OBJECT *el = &pkg->Package.Elements[idx];
  if (el->Type != ACPI_TYPE_INTEGER)
    return def;
  return (uint32_t)(el->Integer.Value & 0xFFFFFFFFULL);
}

static int eval_int_method(ACPI_HANDLE h, const char *method, uint64_t *out) {
  if (!h || !out)
    return -1;
  ACPI_OBJECT obj;
  ACPI_BUFFER buf = {sizeof(obj), &obj};
  ACPI_STATUS st = AcpiEvaluateObject(h, (char *)method, NULL, &buf);
  if (ACPI_FAILURE(st) || obj.Type != ACPI_TYPE_INTEGER)
    return -1;
  *out = obj.Integer.Value;
  return 0;
}

static int read_battery_sta(ACPI_HANDLE h) {
  uint64_t sta = 0;
  if (eval_int_method(h, "_STA", &sta) != 0) {
    /* If _STA is absent, ACPI spec says device is present */
    return 0x1F;
  }
  return (int)(sta & 0xFFFFFFFFULL);
}

static int read_battery_info(ACPI_HANDLE h, uint32_t *out_unit,
                             uint32_t *out_design, uint32_t *out_full) {
  if (!h)
    return -1;

  /* Prefer _BIX (ACPI 4.0+), fall back to _BIF (like Linux battery.c) */
  const char *methods[2] = {"_BIX", "_BIF"};
  for (int m = 0; m < 2; m++) {
    ACPI_BUFFER buf = {ACPI_ALLOCATE_BUFFER, NULL};
    ACPI_STATUS st = AcpiEvaluateObject(h, (char *)methods[m], NULL, &buf);
    if (ACPI_FAILURE(st) || !buf.Pointer) {
      if (buf.Pointer)
        AcpiOsFree(buf.Pointer);
      continue;
    }

    const ACPI_OBJECT *pkg = (const ACPI_OBJECT *)buf.Pointer;
    UINT32 min_count = (m == 0) ? 16 : 9;
    if (pkg->Type == ACPI_TYPE_PACKAGE && pkg->Package.Count >= min_count) {
      /* _BIX has Revision at index 0; _BIF starts directly with Power Unit */
      UINT32 off = (m == 0) ? 1 : 0;
      uint32_t unit = pkg_get_u32(pkg, off + 0, 0);
      uint32_t design = pkg_get_u32(pkg, off + 1, BAT_VAL_UNKNOWN);
      uint32_t full = pkg_get_u32(pkg, off + 2, BAT_VAL_UNKNOWN);
      AcpiOsFree(buf.Pointer);

      *out_unit = unit;
      *out_design = design;
      *out_full = full;
      return 0;
    }
    AcpiOsFree(buf.Pointer);
  }
  return -1;
}

static int read_battery_state(ACPI_HANDLE h, uint32_t *out_state,
                              uint32_t *out_rate, uint32_t *out_cap,
                              uint32_t *out_volt) {
  if (!h)
    return -1;
  ACPI_BUFFER buf = {ACPI_ALLOCATE_BUFFER, NULL};
  ACPI_STATUS st = AcpiEvaluateObject(h, "_BST", NULL, &buf);
  if (ACPI_FAILURE(st) || !buf.Pointer) {
    if (buf.Pointer)
      AcpiOsFree(buf.Pointer);
    return -1;
  }

  const ACPI_OBJECT *pkg = (const ACPI_OBJECT *)buf.Pointer;
  if (pkg->Type != ACPI_TYPE_PACKAGE || pkg->Package.Count < 4) {
    AcpiOsFree(buf.Pointer);
    return -1;
  }

  *out_state = pkg_get_u32(pkg, 0, 0);
  *out_rate = pkg_get_u32(pkg, 1, BAT_VAL_UNKNOWN);
  *out_cap = pkg_get_u32(pkg, 2, BAT_VAL_UNKNOWN);
  *out_volt = pkg_get_u32(pkg, 3, BAT_VAL_UNKNOWN);
  AcpiOsFree(buf.Pointer);
  return 0;
}

static void acpi_power_notify_handler(ACPI_HANDLE handle, UINT32 value,
                                      void *context) {
  (void)handle;
  (void)context;
  if (value == 0x80 || value == 0x81) {
    s_force_refresh = 1;
  }
}

static ACPI_STATUS ac_find_callback(ACPI_HANDLE ObjHandle, UINT32 Level,
                                    void *Context, void **ReturnValue) {
  (void)Level;
  (void)Context;
  (void)ReturnValue;
  if (!s_ac_handle) {
    s_ac_handle = ObjHandle;
    return AE_CTRL_TERMINATE;
  }
  return AE_OK;
}

static ACPI_STATUS bat_find_callback(ACPI_HANDLE ObjHandle, UINT32 Level,
                                     void *Context, void **ReturnValue) {
  (void)Level;
  (void)Context;
  (void)ReturnValue;
  int sta = read_battery_sta(ObjHandle);
  if (!s_bat_handle || (sta & 0x10)) {
    s_bat_handle = ObjHandle;
    if (sta & 0x10)
      return AE_CTRL_TERMINATE;
  }
  return AE_OK;
}

static int valid_capacity(uint32_t v) {
  return (v != 0 && v != BAT_VAL_UNKNOWN);
}

void acpi_battery_init(void) {
  if (s_initialized)
    return;

  bat_lock();
  memset(&s_bat_state, 0, sizeof(s_bat_state));
  s_bat_state.percent = -1;
  bat_unlock();

  AcpiGetDevices("ACPI0003", ac_find_callback, NULL, NULL);
  AcpiGetDevices("PNP0C0A", bat_find_callback, NULL, NULL);

  if (s_bat_handle) {
    AcpiInstallNotifyHandler(s_bat_handle, ACPI_DEVICE_NOTIFY,
                             acpi_power_notify_handler, NULL);
    bat_lock();
    s_bat_state.has_battery_device = 1;
    bat_unlock();
  }
  if (s_ac_handle) {
    AcpiInstallNotifyHandler(s_ac_handle, ACPI_DEVICE_NOTIFY,
                             acpi_power_notify_handler, NULL);
  }

  s_initialized = 1;
  s_force_refresh = 1;
  s_last_poll_ms = 0;

  if (s_bat_handle || s_ac_handle) {
    bootlogf("ACPI Power: bat=%s ac=%s ec=%d",
             s_bat_handle ? "yes" : "no", s_ac_handle ? "yes" : "no",
             acpi_ec_is_ready());
    acpi_battery_poll();
  } else {
    bootlog("ACPI Power: No PNP0C0A battery or ACPI0003 AC adapter found.");
  }
}

void acpi_battery_force_refresh(void) {
  s_force_refresh = 1;
}

void acpi_battery_poll(void) {
  if (!s_initialized || (!s_bat_handle && !s_ac_handle))
    return;

  uint64_t now = get_timer_ms_hires();
  if (!s_force_refresh && s_last_poll_ms != 0 &&
      (now - s_last_poll_ms) < BAT_CACHE_TTL_MS) {
    return;
  }
  s_last_poll_ms = now;
  s_force_refresh = 0;

  int prev_ac = s_bat_state.ac_online;
  int prev_present = s_bat_state.present;
  int prev_percent = s_bat_state.percent;
  int prev_charging = s_bat_state.charging;
  int prev_discharging = s_bat_state.discharging;

  int ac_online = -1;
  if (s_ac_handle) {
    uint64_t psr = 0;
    if (eval_int_method(s_ac_handle, "_PSR", &psr) == 0) {
      ac_online = (psr != 0) ? 1 : 0;
    }
  }

  int present = 0;
  uint32_t unit = s_bat_state.power_unit;
  uint32_t design_cap = s_bat_state.design_capacity;
  uint32_t full_cap = s_bat_state.full_charge_capacity;
  uint32_t st_flags = 0;
  uint32_t rate_now = BAT_VAL_UNKNOWN;
  uint32_t cap_now = BAT_VAL_UNKNOWN;
  uint32_t volt_now = BAT_VAL_UNKNOWN;
  int percent = -1;

  if (s_bat_handle) {
    int sta = read_battery_sta(s_bat_handle);
    present = ((sta & 0x10) != 0) ? 1 : 0;

    if (present) {
      if (!valid_capacity(full_cap) || !prev_present ||
          (ac_online >= 0 && ac_online != prev_ac)) {
        read_battery_info(s_bat_handle, &unit, &design_cap, &full_cap);
      }

      if (read_battery_state(s_bat_handle, &st_flags, &rate_now, &cap_now,
                             &volt_now) == 0) {
        /* Guard against signed 16-bit negative rate in mA mode (Linux battery.c:623) */
        if (unit == 1 && rate_now != BAT_VAL_UNKNOWN &&
            (int16_t)(rate_now & 0xFFFF) < 0) {
          int16_t srate = (int16_t)(rate_now & 0xFFFF);
          rate_now = (uint32_t)(-srate);
        }

        uint32_t denom = valid_capacity(full_cap) ? full_cap : design_cap;
        if (valid_capacity(denom) && cap_now != BAT_VAL_UNKNOWN) {
          uint64_t pct = ((uint64_t)cap_now * 100ULL + denom / 2ULL) / denom;
          if (pct > 100ULL)
            pct = 100ULL;
          percent = (int)pct;
        }
      }
    }
  }

  int charging = (st_flags & BAT_STATE_CHARGING) ? 1 : 0;
  int discharging = (st_flags & BAT_STATE_DISCHARGING) ? 1 : 0;
  int critical = (st_flags & BAT_STATE_CRITICAL) ? 1 : 0;
  int full = (present && st_flags == 0 && percent >= 99) ? 1 : 0;

  if (ac_online < 0) {
    ac_online = (charging || (present && !discharging && st_flags == 0)) ? 1 : 0;
  }

  bat_lock();
  s_bat_state.has_battery_device = (s_bat_handle != NULL) ? 1 : 0;
  s_bat_state.present = present;
  s_bat_state.ac_online = ac_online;
  s_bat_state.charging = charging;
  s_bat_state.discharging = discharging;
  s_bat_state.critical = critical;
  s_bat_state.full = full;
  s_bat_state.percent = percent;
  s_bat_state.power_unit = unit;
  s_bat_state.design_capacity = design_cap;
  s_bat_state.full_charge_capacity = full_cap;
  s_bat_state.capacity_now = cap_now;
  s_bat_state.rate_now = rate_now;
  s_bat_state.voltage_now = volt_now;
  s_bat_state.last_update_ms = now;
  bat_unlock();

  if (prev_present != present || prev_percent != percent ||
      prev_charging != charging || prev_discharging != discharging ||
      prev_ac != ac_online) {
    if (screen_width >= 600 && screen_height >= 200) {
      compositor_invalidate_rect(screen_width - 356 - 22,
                                 screen_height - 64 - 25, 356, 64);
    }
  }
}

void acpi_battery_get_state(acpi_battery_state_t *out) {
  if (!out)
    return;
  bat_lock();
  *out = s_bat_state;
  bat_unlock();
}
