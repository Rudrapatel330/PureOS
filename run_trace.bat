@echo off
set Q=..\1os\tools\qemu\qemu-system-x86_64.exe
set D=..\1os\pureos_uefi.img
del qemu_trace.log 2>nul
%Q% -m 8G -machine q35 -accel tcg -bios ..\1os\tools\OVMF_CODE.fd -drive file=%D%,format=raw,if=none,id=hd0 -device ich9-ahci,id=ahci -device ide-hd,drive=hd0,bus=ahci.0 -serial file:uefi_log_qemu.txt -debugcon file:debug.log -no-reboot -d in_asm,int,cpu_reset,guest_errors -D qemu_trace.log -nographic 2>&1 | findstr /v "^" > run_trace_console.log
