@echo off
echo Starting PureOS UEFI in QEMU (OVMF via pflash, Software Emulation - TCG)...
echo Display: 1920x1080 via bochs-display
echo Serial output goes to uefi_log_qemu.txt
echo OVMF debug goes to ovmf_debug.log

"C:\Program Files\qemu\qemu-system-x86_64.exe" -m 1G ^
  -cpu qemu64,+smep,+smap ^
  -drive file=tools\OVMF_CODE.fd,if=pflash,format=raw,unit=0,readonly=on ^
  -drive file=tools\OVMF_VARS_4M.fd,if=pflash,format=raw,unit=1 ^
  -drive file=pureos_uefi.img,format=raw,index=0,media=disk ^
  -netdev user,id=net0,hostfwd=tcp::8080-:8080 -device pcnet,netdev=net0 ^
  -vga none -device "bochs-display,xres=1920,yres=1080,xmax=2560,ymax=1440" ^
  -serial file:uefi_log_qemu.txt ^
  -debugcon file:ovmf_debug.log -global isa-debugcon.iobase=0x402

echo.
echo QEMU exited.
