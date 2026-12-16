@echo off
REM ==== PureOS DIAGNOSTIC BUILD + MINIMAL-TOUCH PS/2 (Phase A) ====
REM A1: UEFI-stage raw i8042 probe
REM A2: OBF tap ring + counters on lockscreen panel
REM A3: minimal-touch 8042 init (no port disable/reset/CCB churn)
REM A4: ACPI/APIC/PIC mode lines in bootlog
set DIAG_UEFI_FLAGS=-DPUREOS_UEFI_KB_PROBE
set DIAG_KB_FLAGS=-DPUREOS_MINIMAL_PS2
call "%~dp0build.bat"
