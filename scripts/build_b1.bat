@echo off
REM ==== PureOS B1 BUILD: native HID keyboard via OS-owned xHCI ====
REM Enables PUREOS_OS_OWNS_XHCI in pci.c: BIOS-to-OS handoff, controller
REM init, USB enumeration and boot-protocol HID keyboard polling.
REM Running plain build.bat keeps BIOS-owned legacy mode (recovery path).
set XHCI_FLAGS=
call "%~dp0build.bat"
