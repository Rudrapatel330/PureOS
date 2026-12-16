@echo off
REM PureOS QEMU launcher with USB passthrough
REM Uses the same configuration as VirtualBox pure_os VM

set QEMU="C:\Program Files\qemu\qemu-system-x86_64.exe"
set BOOT_DISK=D:\1os-copy\backup\1os\pureos_boot.img
set NVME_DISK=D:\1os-copy\backup\1os\pureos_nvme.img
set SERIAL_LOG=D:\1os-copy\backup\logs.txt

echo Starting PureOS in QEMU with USB passthrough (Samsung Phone)...
echo.


REM Enable crisp nearest-neighbor rendering for SDL if SDL is used
set SDL_RENDER_SCALE_QUALITY=0

REM Display option: gtk with zoom-to-fit=off provides crisp 1:1 pixel rendering with zero blur
set DISPLAY_OPTS=-display gtk,zoom-to-fit=off

echo Launching QEMU with WHPX Hardware Acceleration...
%QEMU% ^
    -accel whpx ^
    -cpu qemu64,+smep,+smap,+aes,+pclmulqdq,+sse4.1,+sse4.2 ^
    -m 4096 ^
    -smp 4 ^
    %DISPLAY_OPTS% ^
    -vga std ^
    -drive file=%BOOT_DISK%,format=raw,if=ide,index=0 ^
    -drive file=%NVME_DISK%,format=raw,if=none,id=nvme0 ^
    -device nvme,serial=pureos-nvme,drive=nvme0 ^
    -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 ^
    -serial file:%SERIAL_LOG% ^
    -net nic,model=pcnet ^
    -net user ^
    -device usb-host,bus=xhci.0,vendorid=0x04e8,productid=0x6860 ^
    -device usb-host,bus=xhci.0,vendorid=0x0a12,productid=0x0001

if %errorlevel% neq 0 (
    echo.
    echo WHPX failed or was unavailable. Falling back to Software Emulation...
    %QEMU% ^
        -cpu max ^
        -m 4096 ^
        -smp 4 ^
        %DISPLAY_OPTS% ^
        -vga std ^
        -drive file=%BOOT_DISK%,format=raw,if=ide,index=0 ^
        -drive file=%NVME_DISK%,format=raw,if=none,id=nvme0 ^
        -device nvme,serial=pureos-nvme,drive=nvme0 ^
        -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 ^
        -serial file:%SERIAL_LOG% ^
        -net nic,model=pcnet ^
        -net user ^
        -device usb-host,bus=xhci.0,vendorid=0x04e8,productid=0x6860 ^
        -device usb-host,bus=xhci.0,vendorid=0x0a12,productid=0x0001
)

echo.
echo QEMU exited.
pause

