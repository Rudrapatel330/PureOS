#include "acpi.h"
#include "../../drivers/bus/ports.h"
#include "../../drivers/bus/timer.h"
#include "../acpica_clean/source/include/acpi.h"
#include "../diag/bootlog.h"
#include "../string.h"

extern void print_serial(const char *s);

/* EC Status Register bits (Linux drivers/acpi/ec.c) */
#define EC_FLAG_OBF     0x01 /* Output Buffer Full (data ready to read) */
#define EC_FLAG_IBF     0x02 /* Input Buffer Full (controller busy) */
#define EC_FLAG_CMD     0x08 /* 1 = Command byte, 0 = Data byte */
#define EC_FLAG_BURST   0x10 /* Burst mode enabled */
#define EC_FLAG_SCI     0x20 /* SCI_EVT pending */

/* EC Commands */
#define EC_CMD_READ     0x80 /* RD_EC */
#define EC_CMD_WRITE    0x81 /* WR_EC */
#define EC_CMD_BURST_EN 0x82
#define EC_CMD_BURST_DIS 0x83
#define EC_CMD_QUERY    0x84 /* QR_EC */

#define EC_TIMEOUT_MS   50   /* Bounded 50ms timeout per wait so UI never hangs */

typedef struct {
  ACPI_HANDLE handle;
  uint16_t data_port;
  uint16_t cmd_port;
  int global_lock;
  int initialized;
  volatile int lock;
} acpi_ec_dev_t;

static acpi_ec_dev_t s_ec = {0};

static inline void ec_spin_lock(volatile int *l) {
  while (__sync_lock_test_and_set(l, 1)) {
    __asm__ volatile("pause");
  }
}

static inline void ec_spin_unlock(volatile int *l) {
  __sync_lock_release(l);
}

static int ec_wait_ibf_clear(uint16_t cmd_port) {
  uint64_t start = get_timer_ms_hires();
  for (uint32_t iter = 0; iter < 50000; iter++) {
    uint8_t st = inb(cmd_port);
    if (st == 0xFF)
      return -1; /* No EC hardware responding */
    if (!(st & EC_FLAG_IBF))
      return 0;
    if ((iter & 0x3F) == 0 && (get_timer_ms_hires() - start) >= EC_TIMEOUT_MS)
      return -1;
    AcpiOsStall(10);
  }
  return -1;
}

static int ec_wait_obf_set(uint16_t cmd_port) {
  uint64_t start = get_timer_ms_hires();
  for (uint32_t iter = 0; iter < 50000; iter++) {
    uint8_t st = inb(cmd_port);
    if (st == 0xFF)
      return -1;
    if (st & EC_FLAG_OBF)
      return 0;
    if ((iter & 0x3F) == 0 && (get_timer_ms_hires() - start) >= EC_TIMEOUT_MS)
      return -1;
    AcpiOsStall(10);
  }
  return -1;
}

static void ec_drain_obf(const acpi_ec_dev_t *ec) {
  for (int i = 0; i < 8; i++) {
    uint8_t st = inb(ec->cmd_port);
    if (st == 0xFF || !(st & EC_FLAG_OBF))
      break;
    (void)inb(ec->data_port);
    AcpiOsStall(5);
  }
}

static int ec_read_byte_unlocked(const acpi_ec_dev_t *ec, uint8_t addr,
                                 uint8_t *out_val) {
  ec_drain_obf(ec);
  if (ec_wait_ibf_clear(ec->cmd_port) != 0)
    return -1;
  outb(ec->cmd_port, EC_CMD_READ);

  if (ec_wait_ibf_clear(ec->cmd_port) != 0)
    return -1;
  outb(ec->data_port, addr);

  if (ec_wait_obf_set(ec->cmd_port) != 0)
    return -1;
  *out_val = inb(ec->data_port);
  return 0;
}

static int ec_write_byte_unlocked(const acpi_ec_dev_t *ec, uint8_t addr,
                                  uint8_t val) {
  ec_drain_obf(ec);
  if (ec_wait_ibf_clear(ec->cmd_port) != 0)
    return -1;
  outb(ec->cmd_port, EC_CMD_WRITE);

  if (ec_wait_ibf_clear(ec->cmd_port) != 0)
    return -1;
  outb(ec->data_port, addr);

  if (ec_wait_ibf_clear(ec->cmd_port) != 0)
    return -1;
  outb(ec->data_port, val);
  return 0;
}

static ACPI_STATUS acpi_ec_space_handler(UINT32 Function,
                                         ACPI_PHYSICAL_ADDRESS Address,
                                         UINT32 BitWidth, UINT64 *Value,
                                         void *HandlerContext,
                                         void *RegionContext) {
  (void)RegionContext;
  acpi_ec_dev_t *ec = (acpi_ec_dev_t *)HandlerContext;
  if (!ec || !ec->initialized || !Value || Address > 0xFF)
    return AE_BAD_PARAMETER;

  uint32_t op = Function & ACPI_IO_MASK;
  if (op != ACPI_READ && op != ACPI_WRITE)
    return AE_BAD_PARAMETER;

  UINT32 bytes = BitWidth / 8;
  if (bytes == 0)
    bytes = 1;
  if (Address + bytes > 0x100)
    return AE_BAD_PARAMETER;

  ec_spin_lock(&ec->lock);

  uint64_t val64 = (op == ACPI_WRITE) ? *Value : 0;
  uint8_t *buf = (uint8_t *)&val64;
  int err = 0;

  for (UINT32 i = 0; i < bytes; i++) {
    uint8_t ec_addr = (uint8_t)(Address + i);
    if (op == ACPI_READ) {
      if (ec_read_byte_unlocked(ec, ec_addr, &buf[i]) != 0) {
        err = -1;
        break;
      }
    } else {
      if (ec_write_byte_unlocked(ec, ec_addr, buf[i]) != 0) {
        err = -1;
        break;
      }
    }
  }

  ec_spin_unlock(&ec->lock);

  if (err != 0)
    return AE_TIME;

  if (op == ACPI_READ)
    *Value = val64;

  return AE_OK;
}

typedef struct {
  uint16_t ports[2];
  int count;
} ec_crs_ctx_t;

static ACPI_STATUS ec_crs_callback(ACPI_RESOURCE *res, void *context) {
  ec_crs_ctx_t *ctx = (ec_crs_ctx_t *)context;
  if (!res || !ctx || ctx->count >= 2)
    return AE_OK;

  if (res->Type == ACPI_RESOURCE_TYPE_IO) {
    if (res->Data.Io.Minimum != 0) {
      ctx->ports[ctx->count++] = (uint16_t)res->Data.Io.Minimum;
    }
  } else if (res->Type == ACPI_RESOURCE_TYPE_FIXED_IO) {
    if (res->Data.FixedIo.Address != 0) {
      ctx->ports[ctx->count++] = (uint16_t)res->Data.FixedIo.Address;
    }
  }
  return AE_OK;
}

static ACPI_STATUS ec_find_callback(ACPI_HANDLE ObjHandle, UINT32 Level,
                                    void *Context, void **ReturnValue) {
  (void)Level;
  (void)Context;
  (void)ReturnValue;

  if (s_ec.initialized)
    return AE_CTRL_TERMINATE;

  ec_crs_ctx_t crs = {{0, 0}, 0};
  AcpiWalkResources(ObjHandle, METHOD_NAME__CRS, ec_crs_callback, &crs);

  uint16_t data_port = (crs.count >= 1) ? crs.ports[0] : 0x62;
  uint16_t cmd_port = (crs.count >= 2) ? crs.ports[1] : 0x66;

  /* Verify hardware actually responds (0xFF = floating bus / no EC) */
  if (inb(cmd_port) == 0xFF) {
    bootlogf("ACPI EC: PNP0C09 found (data=0x%x cmd=0x%x) but status=0xFF, skipping",
             data_port, cmd_port);
    return AE_OK;
  }

  s_ec.handle = ObjHandle;
  s_ec.data_port = data_port;
  s_ec.cmd_port = cmd_port;

  /* Check _GLK to see if Global Lock is required for EC transactions */
  ACPI_BUFFER glk_buf = {sizeof(ACPI_OBJECT), NULL};
  ACPI_OBJECT glk_obj;
  glk_buf.Pointer = &glk_obj;
  if (ACPI_SUCCESS(AcpiEvaluateObject(ObjHandle, "_GLK", NULL, &glk_buf)) &&
      glk_obj.Type == ACPI_TYPE_INTEGER && glk_obj.Integer.Value != 0) {
    s_ec.global_lock = 1;
  }

  s_ec.initialized = 1;

  ACPI_STATUS st = AcpiInstallAddressSpaceHandler(
      ACPI_ROOT_OBJECT, ACPI_ADR_SPACE_EC, acpi_ec_space_handler, NULL, &s_ec);
  if (ACPI_FAILURE(st)) {
    bootlogf("ACPI EC ERROR: AcpiInstallAddressSpaceHandler failed: %s",
             AcpiFormatException(st));
    s_ec.initialized = 0;
    return AE_OK;
  }

  bootlogf("ACPI EC: PNP0C09 active data=0x%x cmd=0x%x glk=%d",
           s_ec.data_port, s_ec.cmd_port, s_ec.global_lock);
  print_serial("ACPI EC: Installed EmbeddedControl space handler.\n");
  return AE_CTRL_TERMINATE;
}

void acpi_ec_init(void) {
  if (s_ec.initialized)
    return;

  memset(&s_ec, 0, sizeof(s_ec));

  /* 1. Prefer DSDT PNP0C09 device */
  AcpiGetDevices("PNP0C09", ec_find_callback, NULL, NULL);
  if (s_ec.initialized)
    return;

  /* 2. Fallback: Check ECDT table if no PNP0C09 was enabled/discovered */
  ACPI_TABLE_ECDT *ecdt = NULL;
  if (ACPI_SUCCESS(AcpiGetTable(ACPI_SIG_ECDT, 1, (ACPI_TABLE_HEADER **)&ecdt)) &&
      ecdt) {
    uint16_t cmd_port = (uint16_t)ecdt->Control.Address;
    uint16_t data_port = (uint16_t)ecdt->Data.Address;
    if (cmd_port != 0 && data_port != 0 && inb(cmd_port) != 0xFF) {
      s_ec.handle = ACPI_ROOT_OBJECT;
      s_ec.data_port = data_port;
      s_ec.cmd_port = cmd_port;
      s_ec.initialized = 1;
      if (ACPI_SUCCESS(AcpiInstallAddressSpaceHandler(
              ACPI_ROOT_OBJECT, ACPI_ADR_SPACE_EC, acpi_ec_space_handler, NULL,
              &s_ec))) {
        bootlogf("ACPI EC: ECDT active data=0x%x cmd=0x%x", data_port, cmd_port);
        print_serial("ACPI EC: Installed ECDT EmbeddedControl space handler.\n");
      } else {
        s_ec.initialized = 0;
      }
    }
  }
}

int acpi_ec_is_ready(void) {
  return s_ec.initialized;
}
