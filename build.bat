@echo off
if not exist build mkdir build

REM ==== Phase B1: native HID keyboard via OS-owned xHCI ====
set XHCI_FLAGS=-DPUREOS_OS_OWNS_XHCI

del /Q build\*.o
del /Q build\*.bin
del /Q os-image.bin pureos.img serial_log.txt

echo Processing Wallpaper...
copy /Y "Gemini_Generated_Image_bjqk4objqk4objqk (1) (2) - Copy.png" src\fs\wallpaper.png >NUL
python optimize_ultra.py >NUL
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Wallpaper Blobs...
.\tools\bin\x86_64-elf-gcc.exe -c src/fs/wallpaper_blobs.S -o build/wallpaper_blobs.o
if %errorlevel% neq 0 exit /b %errorlevel%

echo Assembling Bootloader Stage 1...
D:\nasm\nasm.exe -f bin src/boot/boot_sect.asm -o build/boot_sect.bin
if %errorlevel% neq 0 exit /b %errorlevel%

echo Assembling Bootloader Stage 2...
D:\nasm\nasm.exe -f bin src/boot/stage2.asm -o build/stage2.bin
if %errorlevel% neq 0 exit /b %errorlevel%

echo Assembling Interrupts...
D:\nasm\nasm.exe -f elf64 src/kernel/hal/interrupt.asm -o build/interrupt.o
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Kernel Entry...
D:\nasm\nasm.exe -f elf64 src/kernel/kernel_entry.asm -o build/kernel_entry.o
if %errorlevel% neq 0 exit /b %errorlevel%

:: TEMPORARY: Build C Kernel with ASM Entry
echo Assembling ASM Entry...
D:\nasm\nasm.exe src/kernel/pure_kernel.asm -f elf64 -o build/pure_kernel.o
if %errorlevel% neq 0 exit /b %errorlevel%

echo Assembling ISR Stubs...
D:\nasm\nasm.exe -f elf64 src/kernel/hal/isr.asm -o build/isr_stubs.o
if %errorlevel% neq 0 exit /b %errorlevel%

echo Assembling GDT and IDT helpers...
D:\nasm\nasm.exe -f elf64 src/kernel/hal/idt_load.asm -o build/idt_load.o
if %errorlevel% neq 0 exit /b %errorlevel%

D:\nasm\nasm.exe -f elf64 src/kernel/hal/gdt_flush.asm -o build/gdt_flush.o
if %errorlevel% neq 0 exit /b %errorlevel%

D:\nasm\nasm.exe -f elf64 src/kernel/hal/trampoline.asm -o build/trampoline.o
if %errorlevel% neq 0 exit /b %errorlevel%

D:\nasm\nasm.exe -f elf64 src/kernel/hal/setjmp.asm -o build/setjmp.o
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling C Kernel...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large %XHCI_FLAGS% -c src/kernel/kernel.c -o build/kernel.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/screenshot_core.c -o build/screenshot_core.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Font...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/font.c -o build/font.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/font16_aa.c -o build/font16_aa.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/ttf_font.c -o build/ttf_font.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui -Isrc/lib
if %errorlevel% neq 0 exit /b %errorlevel%


echo Compiling IDT/ISR...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/idt.c -o build/idt.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/isr.c -o build/isr.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Crash Recovery...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/diag/crash.c -o build/crash.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Hang Recovery...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/diag/hang.c -o build/hang.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Drivers/Utils...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/video/lfb_driver.c -o build/lfb_driver.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/mm/memmap.c -o build/memmap.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/mm/early_memblock.c -o build/early_memblock.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/mm/buddy.c -o build/buddy.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/partition.c -o build/partition.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling UEFI Bootloader...
x86_64-w64-mingw32-gcc -mno-red-zone -mwindows -e efi_main -nostdlib "-Wl,--subsystem,10" %DIAG_UEFI_FLAGS% src/boot/uefi/boot.c -o build/BOOTX64.EFI
if %errorlevel% neq 0 exit /b %errorlevel%


.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/video/vga.c -o build/vga.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/video/bga.c -o build/bga.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/bus/ports.c -o build/ports.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large %DIAG_KB_FLAGS% -c src/drivers/input/keyboard.c -o build/keyboard.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/input/mouse.c -o build/mouse.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/bus/timer.c -o build/timer.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/bus/rtc.c -o build/rtc.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/storage/ata.c -o build/ata.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/storage/disk.c -o build/disk.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/sound/speaker.c -o build/speaker.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/net/pcnet.c -o build/pcnet.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/virtio/virtio_net.c -o build/virtio_net.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/virtio/virtio_queue.c -o build/virtio_queue.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/virtio/virtio_pci.c -o build/virtio_pci.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/virtio/virtio_gpu.c -o build/virtio_gpu.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large %XHCI_FLAGS% -c src/drivers/bus/pci.c -o build/pci.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/storage/ahci.c -o build/ahci.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling NVMe Driver...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/storage/nvme.c -o build/nvme.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/sound/es1370.c -o build/es1370.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/sound/ac97.c -o build/ac97.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Camera Driver...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/video/camera.c -o build/camera.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/usb/uhci.c -o build/uhci.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers/usb
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/usb/usb.c -o build/usb.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers/usb
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling UVC Driver...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/usb/uvc.c -o build/uvc.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers/usb
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling OHCI Driver...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/usb/ohci.c -o build/ohci.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers/usb
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling MTP Driver...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/usb/mtp.c -o build/mtp.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers/usb -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/sound/wav.c -o build/wav.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/sound/mp3.c -o build/mp3.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/video/blitter.c -o build/blitter.o -Iinclude -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Kernel Components...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -D__PUREOS__ -DACPI_USE_LOCAL_CACHE -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/acpi/acpi.c -o build/acpi.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/kernel/acpica_clean/source/include
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -D__PUREOS__ -DACPI_USE_LOCAL_CACHE -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/acpi/acpi_ec.c -o build/acpi_ec.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/kernel/acpica_clean/source/include
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -D__PUREOS__ -DACPI_USE_LOCAL_CACHE -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/acpi/acpi_battery.c -o build/acpi_battery.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/kernel/acpica_clean/source/include
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -D__PUREOS__ -DACPI_USE_LOCAL_CACHE -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/acpi_osl.c -o build/acpi_osl.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/kernel/acpica_clean/source/include
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/apic.c -o build/apic.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/smp.c -o build/smp.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/cpu.c -o build/cpu.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/gdt.c -o build/gdt.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/hal.c -o build/hal.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/mm/mem.c -o build/mem.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/pic.c -o build/pic.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/string.c -o build/string.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Profiler...
if exist build\profiler.o del /Q build\profiler.o
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/diag/profiler.c -o build/profiler.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling SIMD (SSE2)...
if exist build\simd.o del /Q build\simd.o
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/simd.c -o build/simd.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling 2D Graphics API...
if exist build\gfx_2d.o del /Q build\gfx_2d.o
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/gfx_2d.c -o build/gfx_2d.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Graphics Device Abstraction...
if exist build\gfx_device.o del /Q build\gfx_device.o
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/gfx_device.c -o build/gfx_device.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling VMSVGA...
if exist build\vmsvga.o del /Q build\vmsvga.o
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/video/vmsvga.c -o build/vmsvga.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling SVGA3D Command Builder...
if exist build\svga3d.o del /Q build\svga3d.o
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/video/svga3d.c -o build/svga3d.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling VMSVGA 3D Driver...
if exist build\vmsvga3d.o del /Q build\vmsvga3d.o
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/video/vmsvga3d.c -o build/vmsvga3d.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling 2D Graphics Unit Tests...
if exist build\gfx_2d_test.o del /Q build\gfx_2d_test.o
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/gfx_2d_test.c -o build/gfx_2d_test.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Debugger...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/diag/debug.c -o build/debug.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/diag/bootlog.c -o build/bootlog.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling WiFi...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/net/wifi.c -o build/wifi.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Bluetooth / BTstack...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/bluetooth/bt_core.c -o build/bt_core.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/bluetooth
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/window.c -o build/window.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/anim.c -o build/anim.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/desktop.c -o build/desktop.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/apps.c -o build/apps.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/compositor.c -o build/compositor.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/ui/ctxmenu.c -o build/ctxmenu.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/ui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/sched/task.c -o build/task.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/sched/sched.c -o build/sched.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/config.c -o build/config.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/ui_layout.c -o build/ui_layout.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/theme.c -o build/theme.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/workspace.c -o build/workspace.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/dragdrop.c -o build/dragdrop.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/clipboard.c -o build/clipboard.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/random.c -o build/random.o
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/base64.c -o build/base64.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/sched/syscall.c -o build/syscall.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc\fs -Isrc\drivers
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling IPC...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/sched/ipc.c -o build/ipc.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc\fs
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Futex...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/sched/futex.c -o build/futex.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc\fs
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Unix Sockets and Memfd...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/core/unix_sock.c -o build/unix_sock.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/memfd.c -o build/memfd.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

D:\nasm\nasm.exe -f elf64 src/kernel/hal/syscall_entry.asm -o build/syscall_entry_asm.o
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/mail_core.c -o build/mail_core.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Image Support...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/image.c -o build/image.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/lib
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/paging.c -o build/paging.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/mm/vm.c -o build/vm.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/sched/elf.c -o build/elf.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling POSIX Compatibility...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/lib/math.c -o build/math.o -Iinclude
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/lib/tinyexpr.c -o build/tinyexpr.o -Iinclude -Isrc/lib
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -Wno-int-conversion -c src/lib/stdio_wrapper.c -o build/stdio_wrapper.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Shell and Filesystem...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/shell/shell.c -o build/shell.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/fs -Isrc/apps/mail
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/ramfs.c -o build/ramfs.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/fat.c -o build/fat.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/fs.c -o build/fs.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/vfs.c -o build/vfs.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/devfs.c -o build/devfs.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/pipe.c -o build/pipe.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/ext2.c -o build/ext2.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/procfs.c -o build/procfs.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Block Buffer Cache...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/vfs_cache.c -o build/vfs_cache.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/page_cache.c -o build/page_cache.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/fs -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/sound/audio.c -o build/audio.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/wm/purewm.c -o build/purewm.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/sched/signal.c -o build/signal.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/cpu_power.c -o build/cpu_power.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/sound/hda.c -o build/hda.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Applications...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/system/terminal.c -o build/terminal.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/games/pong.c -o build/pong.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/games/hillclimb.c -o build/hillclimb.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/productivity/autocomplete.c -o build/autocomplete.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/productivity/calculator.c -o build/calculator.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/media/paint.c -o build/paint.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/system/filemgr.c -o build/filemgr.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/system/explorer.c -o build/explorer.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/media/song_player.c -o build/song_player.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/productivity/editor.c -o build/editor.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -Wno-override-init -mcmodel=large -c src/gui/explorer_icons.c -o build/explorer_icons.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Chat App...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/productivity/chat.c -o build/chat.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Phone App...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/productivity/phone.c -o build/phone.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Recorder App...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/media/recorder.c -o build/recorder.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Audio Test App...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/tests/audio_recv_test.c -o build/audio_recv_test.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Camera App...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/media/camera.c -o build/camera_app.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling PureShare App...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/productivity/pureshare.c -o build/pureshare.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/fs -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/lwip/src/include -Isrc/net/lwip_port
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/lib/qrcodegen.c -o build/qrcodegen.o -Iinclude -Isrc/lib
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -Wno-unused-parameter -mcmodel=large -c src/lib/mupdf_stubs.c -o build/mupdf_stubs.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Imupdf/include
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -Wno-unused-function -Wno-unused-parameter -mcmodel=large -c src/apps/productivity/pdfreader.c -o build/pdfreader.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Imupdf/include -DFZ_ENABLE_ICC=0 -DFZ_ENABLE_JS=0 -DFZ_ENABLE_SVG=0 -DFZ_ENABLE_EPUB=0 -DFZ_ENABLE_HTML=0 -DFZ_ENABLE_CBZ=0 -DFZ_ENABLE_XPS=0 -DNOCJK
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/system/settings.c -o build/settings.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/system/lockscreen.c -o build/lockscreen.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/system/taskmgr.c -o build/taskmgr.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/media/photos.c -o build/photos.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling PurePoint App...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/productivity/purepoint.c -o build/purepoint.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/mail/mail_storage.c -o build/mail_storage.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/fs -Isrc/apps/mail
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/mail/mail_app.c -o build/mail_app.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/fs -Isrc/apps/mail
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/taskbar.c -o build/taskbar.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/action_center.c -o build/action_center.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/notification.c -o build/notification.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/shellbar_color.c -o build/shellbar_color.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/startmenu.c -o build/startmenu.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/sysmenu.c -o build/sysmenu.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/sysmon.c -o build/sysmon.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/hudmenu.c -o build/hudmenu.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/fs -Isrc/lib
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling H.264 Support...
if not exist build\h264bsd.a (
    cmd /c .\build_h264bsd.bat
    if errorlevel 1 exit /b 1
)

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/video/video_h264.c -o build/video_h264.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/fs -Isrc/lib -Isrc/lib/h264bsd/src
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Video Support...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/video/video_dev.c -o build/video_dev.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/fs -Isrc/lib
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/media/videoplayer.c -o build/videoplayer.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/browser/dom.c -o build/dom.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/browser/css.c -o build/css.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/browser/layout.c -o build/layout.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-g++.exe -std=c++17 -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -mcmodel=large -fno-exceptions -fno-rtti -fno-use-cxa-atexit -DEA_COMPILER_NO_STANDARD_CPP_LIBRARY=1 -D__linux__=1 -c src/gui/browser_container.cpp -o build/browser_container.o -Iinclude -Isrc/lib/std_bridge -Isrc/lib/EASTL/include -Isrc/lib/EABase/include/Common -Isrc/lib/litehtml/include -Isrc/lib/litehtml/include/litehtml -Isrc/gui -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -I./cairo-1.16.0/src -I./pixman-0.42.2/pixman
if %errorlevel% neq 0 exit /b %errorlevel%

if exist build\js.o del /Q build\js.o
if exist build\browser.o del /Q build\browser.o

echo Building QuickJS Kernel Library (If needed)...
if not exist build\libquickjs_k.a (
    powershell -ExecutionPolicy Bypass -File build_quickjs.ps1
    if errorlevel 1 exit /b 1
)

echo Building Pixman Kernel Library (If needed)...
if not exist build\libpixman_k.a (
    powershell -ExecutionPolicy Bypass -File build_pixman_k.ps1
    if errorlevel 1 exit /b 1
)

echo Building Cairo Kernel Library (If needed)...
if not exist build\libcairo_k.a (
    powershell -ExecutionPolicy Bypass -File build_cairo_k.ps1
    if errorlevel 1 exit /b 1
)

echo Compiling Cairo/QuickJS Kernel Stubs...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/cairo_quickjs_stubs.c -o build/cairo_quickjs_stubs.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling QuickJS JS Bridge...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/browser/js.c -o build/js.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/apps -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/system -Isrc/apps/media -Isrc/apps/productivity -Isrc/apps/games -Isrc/apps/tests -Isrc/apps/browser -Isrc/lib/quickjs
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/productivity/browser.c -o build/browser.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/apps/browser
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Network Stack...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/core/net_core.c -o build/net_core.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/lwip/src/include -Isrc/net/lwip_port
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/security/wpa2.c -o build/wpa2.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/core/arp.c -o build/arp.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/core/ipv4.c -o build/ipv4.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/core/udp.c -o build/udp.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/core/tcp.c -o build/tcp.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/lwip/src/include -Isrc/net/lwip_port
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/protocols/dns.c -o build/dns.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/lwip/src/include -Isrc/net/lwip_port
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/protocols/smtp.c -o build/smtp.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/protocols/http.c -o build/http.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/security/adblock.c -o build/adblock.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -msse4.1 -maes -mpclmul -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/security/tls.c -o build/tls.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/lib/bearssl/inc
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/protocols/dhcp.c -o build/dhcp.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security
if %errorlevel% neq 0 exit /b %errorlevel%

REM tls12.c disabled for now - causes page faults
REM .\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/security/tls12.c -o build/tls12.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/net -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/core -Isrc/net/protocols -Isrc/net/security -Isrc/net/lib/bearssl/inc

echo Compiling C++ Runtime (EASTL)...
.\tools\bin\x86_64-elf-g++.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -fno-exceptions -fno-rtti -DEA_COMPILER_NO_STANDARD_CPP_LIBRARY=1 -D__linux__=1 -c src/kernel/eastl_bridge.cpp -o build/eastl_bridge.o -Iinclude -Isrc/lib/std_bridge -Isrc/lib/EASTL/include -Isrc/lib/EABase/include/Common
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-g++.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -fno-exceptions -fno-rtti -DEA_COMPILER_NO_STANDARD_CPP_LIBRARY=1 -D__linux__=1 -c src/lib/EASTL/source/allocator_eastl.cpp -o build/allocator_eastl.o -Iinclude -Isrc/lib/std_bridge -Isrc/lib/EASTL/include -Isrc/lib/EABase/include/Common
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-g++.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -fno-exceptions -fno-rtti -DEA_COMPILER_NO_STANDARD_CPP_LIBRARY=1 -D__linux__=1 -c src/lib/EASTL/source/assert.cpp -o build/eastl_assert.o -Iinclude -Isrc/lib/std_bridge -Isrc/lib/EASTL/include -Isrc/lib/EABase/include/Common
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-g++.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -fno-exceptions -fno-rtti -DEA_COMPILER_NO_STANDARD_CPP_LIBRARY=1 -D__linux__=1 -c src/lib/EASTL/source/string.cpp -o build/eastl_string.o -Iinclude -Isrc/lib/std_bridge -Isrc/lib/EASTL/include -Isrc/lib/EABase/include/Common
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-g++.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -fno-exceptions -fno-rtti -DEA_COMPILER_NO_STANDARD_CPP_LIBRARY=1 -D__linux__=1 -c src/lib/EASTL/source/numeric_limits.cpp -o build/numeric_limits.o -Iinclude -Isrc/lib/std_bridge -Isrc/lib/EASTL/include -Isrc/lib/EABase/include/Common
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-g++.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -fno-exceptions -fno-rtti -DEA_COMPILER_NO_STANDARD_CPP_LIBRARY=1 -D__linux__=1 -c src/lib/EASTL/source/red_black_tree.cpp -o build/red_black_tree.o -Iinclude -Isrc/lib/std_bridge -Isrc/lib/EASTL/include -Isrc/lib/EABase/include/Common
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-g++.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -fno-exceptions -fno-rtti -DEA_COMPILER_NO_STANDARD_CPP_LIBRARY=1 -D__linux__=1 -c src/lib/EASTL/source/hashtable.cpp -o build/hashtable.o -Iinclude -Isrc/lib/std_bridge -Isrc/lib/EASTL/include -Isrc/lib/EABase/include/Common
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling Litehtml (If needed)...
if not exist build\litehtml.a (
    cmd /c .\build_litehtml.bat
    if errorlevel 1 exit /b 1
)

echo Compiling lwIP (If needed)...
if not exist build\lwip.a (
    powershell -ExecutionPolicy Bypass -File build_lwip.ps1
    if errorlevel 1 exit /b 1
)

echo Compiling BearSSL (This may take a moment)...
powershell -ExecutionPolicy Bypass -File build_bearssl.ps1
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling SpeexDSP (This may take a moment)...
powershell -ExecutionPolicy Bypass -File build_speexdsp.ps1
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -fno-omit-frame-pointer -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/diag/panic.c -o build/panic.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal -Isrc/drivers -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/drivers/input -Isrc/drivers/video -Isrc/drivers/storage -Isrc/drivers/net -Isrc/drivers/sound -Isrc/drivers/bus -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c test_simple.c -o build/test_simple.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/diag/tests.c -o build/tests.o -Iinclude -Isrc/kernel -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/mm -Isrc/kernel/sched -Isrc/kernel/wm -Isrc/kernel/diag -Isrc/kernel/acpi -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%

echo Assembling Fonts...
D:\nasm\nasm.exe -f elf64 src/lib/fonts.asm -o build/fonts.o

echo === Building Rust components ===
cd rust
cargo build --release --target-dir %TEMP%\pureos_rust_build
if %errorlevel% neq 0 (
    echo Rust build FAILED!
    exit /b %errorlevel%
)
cd ..

echo Linking Kernel...
.\tools\bin\x86_64-elf-ld.exe -T linker.ld -o build/kernel.bin build/pure_kernel.o build/isr_stubs.o build/idt_load.o build/gdt_flush.o build/trampoline.o build/setjmp.o build/kernel.o build/screenshot_core.o build/gdt.o build/cpu.o build/smp.o build/mem.o build/memmap.o build/early_memblock.o build/buddy.o build/pic.o build/idt.o build/isr.o build/crash.o build/hang.o build/vga.o build/bga.o build/lfb_driver.o build/vmsvga.o build/svga3d.o build/vmsvga3d.o build/font.o build/font16_aa.o build/ttf_font.o build/ports.o build/keyboard.o build/mouse.o build/timer.o build/rtc.o build/ata.o build/disk.o build/speaker.o build/pcnet.o build/virtio_net.o build/virtio_queue.o build/virtio_pci.o build/virtio_gpu.o build/pci.o build/ahci.o build/nvme.o build/es1370.o build/ac97.o build/camera.o build/uhci.o build/ohci.o build/usb.o build/uvc.o build/mtp.o build/wav.o build/mp3.o build/wifi.o build/bt_core.o build/blitter.o build/hal.o build/string.o build/simd.o build/gfx_2d.o build/gfx_device.o build/gfx_2d_test.o build/profiler.o build/random.o build/base64.o build/math.o build/tinyexpr.o build/stdio_wrapper.o build/acpi.o build/acpi_ec.o build/acpi_battery.o build/acpi_osl.o build/apic.o build/window.o build/anim.o build/compositor.o build/desktop.o build/apps.o build/ctxmenu.o build/task.o build/sched.o build/clipboard.o build/dragdrop.o build/syscall.o build/ipc.o build/futex.o build/unix_sock.o build/memfd.o build/syscall_entry_asm.o build/mail_core.o build/mail_storage.o build/mail_app.o build/image.o build/paging.o build/vm.o build/elf.o build/shell.o build/ramfs.o build/fat.o build/partition.o build/fs.o build/vfs.o build/devfs.o build/pipe.o build/ext2.o build/procfs.o build/vfs_cache.o build/page_cache.o build/audio.o build/purewm.o build/signal.o build/cpu_power.o build/hda.o build/terminal.o build/pong.o build/hillclimb.o build/autocomplete.o build/calculator.o build/paint.o build/filemgr.o build/explorer.o build/song_player.o build/explorer_icons.o build/editor.o build/camera_app.o build/lockscreen.o build/taskmgr.o build/photos.o build/purepoint.o build/taskbar.o build/action_center.o build/notification.o build/shellbar_color.o build/startmenu.o build/sysmenu.o build/sysmon.o build/hudmenu.o build/settings.o build/config.o build/theme.o build/workspace.o build/video_dev.o build/video_h264.o build/videoplayer.o build/dom.o build/css.o build/layout.o build/browser_container.o build/js.o build/cairo_quickjs_stubs.o build/browser.o build/chat.o build/phone.o build/audio_recv_test.o build/recorder.o build/pureshare.o build/qrcodegen.o build/net_core.o build/wpa2.o build/arp.o build/ipv4.o build/udp.o build/tcp.o build/dns.o build/smtp.o build/http.o build/adblock.o build/tls.o build/dhcp.o build/test_simple.o build/tests.o build/panic.o build/debug.o build/bootlog.o build/wallpaper_blobs.o build/mupdf_stubs.o build/pdfreader.o build/fonts.o build/ui_layout.o build/eastl_bridge.o build/allocator_eastl.o build/eastl_assert.o build/eastl_string.o build/numeric_limits.o build/red_black_tree.o build/hashtable.o build/libquickjs_k.a build/libcairo_k.a build/libpixman_k.a build/h264bsd.a build/mupdf.a build/lwip.a build/bearssl.a build/speexdsp.a build/litehtml.a build/libacpica.a %TEMP%\pureos_rust_build\x86_64-unknown-none\release\libpureos_rust.a --oformat binary
if %errorlevel% neq 0 exit /b %errorlevel%

echo Linking Kernel (ELF)...
.\tools\bin\x86_64-elf-ld.exe -T linker.ld -o build/kernel.elf build/pure_kernel.o build/isr_stubs.o build/idt_load.o build/gdt_flush.o build/trampoline.o build/setjmp.o build/kernel.o build/screenshot_core.o build/gdt.o build/cpu.o build/smp.o build/mem.o build/memmap.o build/early_memblock.o build/buddy.o build/pic.o build/idt.o build/isr.o build/crash.o build/hang.o build/vga.o build/bga.o build/lfb_driver.o build/vmsvga.o build/svga3d.o build/vmsvga3d.o build/font.o build/font16_aa.o build/ttf_font.o build/ports.o build/keyboard.o build/mouse.o build/timer.o build/rtc.o build/ata.o build/disk.o build/speaker.o build/pcnet.o build/virtio_net.o build/virtio_queue.o build/virtio_pci.o build/virtio_gpu.o build/pci.o build/ahci.o build/nvme.o build/es1370.o build/ac97.o build/camera.o build/uhci.o build/ohci.o build/usb.o build/uvc.o build/mtp.o build/wav.o build/mp3.o build/wifi.o build/bt_core.o build/blitter.o build/hal.o build/string.o build/simd.o build/gfx_2d.o build/gfx_device.o build/gfx_2d_test.o build/profiler.o build/random.o build/base64.o build/math.o build/tinyexpr.o build/stdio_wrapper.o build/acpi.o build/acpi_ec.o build/acpi_battery.o build/acpi_osl.o build/apic.o build/window.o build/anim.o build/compositor.o build/desktop.o build/apps.o build/ctxmenu.o build/task.o build/sched.o build/clipboard.o build/dragdrop.o build/syscall.o build/ipc.o build/futex.o build/unix_sock.o build/memfd.o build/syscall_entry_asm.o build/mail_core.o build/mail_storage.o build/mail_app.o build/image.o build/paging.o build/vm.o build/elf.o build/shell.o build/ramfs.o build/fat.o build/partition.o build/fs.o build/vfs.o build/devfs.o build/pipe.o build/ext2.o build/procfs.o build/vfs_cache.o build/page_cache.o build/audio.o build/purewm.o build/signal.o build/cpu_power.o build/hda.o build/terminal.o build/pong.o build/hillclimb.o build/autocomplete.o build/calculator.o build/paint.o build/filemgr.o build/explorer.o build/song_player.o build/explorer_icons.o build/editor.o build/camera_app.o build/lockscreen.o build/taskmgr.o build/photos.o build/purepoint.o build/taskbar.o build/action_center.o build/notification.o build/shellbar_color.o build/startmenu.o build/sysmenu.o build/sysmon.o build/hudmenu.o build/settings.o build/config.o build/theme.o build/workspace.o build/video_dev.o build/video_h264.o build/videoplayer.o build/dom.o build/css.o build/layout.o build/browser_container.o build/js.o build/cairo_quickjs_stubs.o build/browser.o build/chat.o build/phone.o build/audio_recv_test.o build/recorder.o build/pureshare.o build/qrcodegen.o build/net_core.o build/wpa2.o build/arp.o build/ipv4.o build/udp.o build/tcp.o build/dns.o build/smtp.o build/http.o build/adblock.o build/tls.o build/dhcp.o build/test_simple.o build/tests.o build/panic.o build/debug.o build/bootlog.o build/wallpaper_blobs.o build/mupdf_stubs.o build/pdfreader.o build/fonts.o build/ui_layout.o build/eastl_bridge.o build/allocator_eastl.o build/eastl_assert.o build/eastl_string.o build/numeric_limits.o build/red_black_tree.o build/hashtable.o build/libquickjs_k.a build/libcairo_k.a build/libpixman_k.a build/h264bsd.a build/mupdf.a build/lwip.a build/bearssl.a build/speexdsp.a build/litehtml.a build/libacpica.a %TEMP%\pureos_rust_build\x86_64-unknown-none\release\libpureos_rust.a
if %errorlevel% neq 0 exit /b %errorlevel%

echo Creating OS Image...
copy /b build\boot_sect.bin + build\stage2.bin + build\kernel.bin os-image.bin
if %errorlevel% neq 0 exit /b %errorlevel%

echo Creating Debug Disk (pureos.img)...
python make_debug_disk.py
if %errorlevel% neq 0 exit /b %errorlevel%



echo Building User-space Programs...
echo Assembling CRT0...
D:\nasm\nasm.exe -f elf64 src/lib/crt0.asm -o build/crt0.o
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling libc...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -O2 -Wall -Iinclude -Isrc\lib -c src/lib/libc.c -o build/libc.o
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling libpure...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -O2 -Wall -Iinclude -Isrc\lib -c src/lib/libpure.c -o build/libpure.o
if %errorlevel% neq 0 exit /b %errorlevel%

set USER_CFLAGS=-ffreestanding -mno-red-zone -O2 -Wall -Iinclude -Isrc\lib -Isrc\kernel -Isrc
set USER_LDFLAGS=-nostdlib -T src/lib/user.ld

echo Building purebox.exe...
.\tools\bin\x86_64-elf-gcc.exe %USER_CFLAGS% src/apps/tests/purebox.c build/crt0.o build/libc.o %USER_LDFLAGS% -o build/purebox.exe
if %errorlevel% neq 0 exit /b %errorlevel%

echo Building wm_test.exe...
.\tools\bin\x86_64-elf-gcc.exe %USER_CFLAGS% src/apps/tests/wm_test.c build/crt0.o build/libc.o build/libpure.o %USER_LDFLAGS% -o build/wm_test.exe
if %errorlevel% neq 0 exit /b %errorlevel%

echo Building test_user.exe...
.\tools\bin\x86_64-elf-gcc.exe %USER_CFLAGS% src/apps/tests/test_user.c build/crt0.o build/libc.o build/libpure.o %USER_LDFLAGS% -o build/test_user.exe
if %errorlevel% neq 0 exit /b %errorlevel%

echo Building argv_test.exe...
.\tools\bin\x86_64-elf-gcc.exe %USER_CFLAGS% src/apps/tests/argv_test.c build/crt0.o build/libc.o build/libpure.o %USER_LDFLAGS% -o build/argv_test.exe
if %errorlevel% neq 0 exit /b %errorlevel%

echo Building job.exe...
.\tools\bin\x86_64-elf-gcc.exe %USER_CFLAGS% src/apps/tests/job.c build/crt0.o build/libc.o build/libpure.o %USER_LDFLAGS% -o build/job.exe
if %errorlevel% neq 0 exit /b %errorlevel%

echo Building socktest.exe...
.\tools\bin\x86_64-elf-gcc.exe %USER_CFLAGS% src/apps/tests/socktest.c build/crt0.o build/libc.o build/libpure.o %USER_LDFLAGS% -o build/socktest.exe
if %errorlevel% neq 0 exit /b %errorlevel%

echo Uploading User-space Programs to pureos.img...
python upload_pdf.py build\purebox.exe
python upload_pdf.py build\test_user.exe
python upload_pdf.py build\argv_test.exe
python upload_pdf.py build\wm_test.exe
python upload_pdf.py build\job.exe
python upload_pdf.py build\socktest.exe

REM Upload PDFs to data disk
if exist pdftest.pdf (
    python upload_pdf.py pdftest.pdf
)
if exist "Building OS Networking and Search.pdf" (
    python upload_pdf.py "Building OS Networking and Search.pdf"
)

REM Upload Presentations to data disk
if exist VULTUREX.PPT (
    python upload_pdf.py VULTUREX.PPT
)
if exist VULTUREX.DECK (
    python upload_pdf.py VULTUREX.DECK
)

REM Upload Videos to data disk
if exist videos\TEMO.mp4 (
    python upload_pdf.py videos\TEMO.mp4
)

REM Build UEFI disk AFTER all uploads so pure_data.img has EVERYTHING
echo Creating UEFI Debug Disk (pureos_uefi.img)...
python make_uefi_disk.py
if %errorlevel% neq 0 exit /b %errorlevel%

echo Syncing QEMU boot disk (pureos_boot.img)...
copy /Y pureos.img pureos_boot.img >NUL

echo Done.
