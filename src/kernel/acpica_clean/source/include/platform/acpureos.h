#ifndef __ACPUREOS_H__
#define __ACPUREOS_H__

#include <stdint.h>
#include <stdarg.h>

#define ACPI_MACHINE_WIDTH 64

#define COMPILER_DEPENDENT_INT64   int64_t
#define COMPILER_DEPENDENT_UINT64  uint64_t

// Do NOT use standard C headers; use ACPICA's internal implementations
// #define ACPI_USE_SYSTEM_CLIBRARY
// #define ACPI_USE_STANDARD_HEADERS

#define ACPI_FLUSH_CPU_CACHE()

// PureOS specific implementations of OSL functions will handle locks
#define ACPI_SPINLOCK void*
#define ACPI_SEMAPHORE void*
#define ACPI_MUTEX void*
#define ACPI_CPU_FLAGS unsigned long

#endif
