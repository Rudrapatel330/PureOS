@echo off
echo Starting PureOS in QEMU (Native WHPX Acceleration)...

"C:\Program Files\qemu\qemu-system-x86_64.exe" -m 4G ^
  -accel whpx -cpu qemu64,+smep,+smap,+aes,+pclmulqdq,+sse4.1,+sse4.2 ^
  -drive file=pureos.img,format=raw,index=0,media=disk ^
  -netdev user,id=net0,hostfwd=tcp::8080-:8080 -device pcnet,netdev=net0 ^
  -vga std ^
  -audiodev dsound,id=snd0 -device AC97,audiodev=snd0 ^
  -serial file:serial_log_qemu.txt

if %errorlevel% neq 0 (
    echo.
    echo QEMU failed with WHPX. Falling back to Software Emulation...
    "C:\Program Files\qemu\qemu-system-x86_64.exe" -m 4G ^
      -cpu qemu64,+smep,+smap,+aes,+pclmulqdq,+sse4.1,+sse4.2 ^
      -drive file=pureos.img,format=raw,index=0,media=disk ^
      -netdev user,id=net0,hostfwd=tcp::8080-:8080 -device pcnet,netdev=net0 ^
      -vga std ^
      -audiodev dsound,id=snd0 -device AC97,audiodev=snd0 ^
      -serial file:serial_log_qemu.txt
)
