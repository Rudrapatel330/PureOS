@echo off
REM ==== PureOS DIAGNOSTIC BUILD (Phase A) ====
REM A1: UEFI-stage raw i8042 probe (type for 8s before ExitBootServices)
REM A2: OBF tap ring + counters on lockscreen panel
REM A4: ACPI/APIC/PIC mode lines in bootlog
set DIAG_UEFI_FLAGS=-DPUREOS_UEFI_KB_PROBE
call "%~dp0build.bat"
