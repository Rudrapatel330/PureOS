@echo off
cd /d "D:\1os-copy\backup\1os"
if exist uefi_serial.log del uefi_serial.log
"C:\Program Files\qemu\qemu-system-x86_64.exe" -m 4G -accel tcg -cpu qemu64,+smep,+smap -drive "file=tools\OVMF_CODE.fd,if=pflash,format=raw,unit=0,readonly=on" -drive "file=tools\OVMF_VARS_4M.fd,if=pflash,format=raw,unit=1" -drive "file=pureos_uefi.img,format=raw,index=0,media=disk" -vga none -device "bochs-display,xres=1920,yres=1080" -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 -device usb-mouse,bus=xhci.0 -serial file:uefi_serial.log
pause
