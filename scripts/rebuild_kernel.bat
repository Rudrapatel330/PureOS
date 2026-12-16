@echo off
echo Assembling ASM Entry...
D:\nasm\nasm.exe src/kernel/pure_kernel.asm -f elf64 -o build/pure_kernel.o
if %errorlevel% neq 0 exit /b %errorlevel%
D:\nasm\nasm.exe -f elf64 src/kernel/hal/isr.asm -o build/isr_stubs.o
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling UEFI Bootloader...
x86_64-w64-mingw32-gcc -mno-red-zone -mwindows -e efi_main -nostdlib "-Wl,--subsystem,10" src/boot/uefi/boot.c -o build/BOOTX64.EFI
if %errorlevel% neq 0 exit /b %errorlevel%

echo Compiling C Kernel...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/task.c -o build/task.o -Iinclude -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/string.c -o build/string.o -Iinclude -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/sched.c -o build/sched.o -Iinclude -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/tests.c -o build/tests.o -Iinclude -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/smp.c -o build/smp.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/cpu_power.c -o build/cpu_power.o -Iinclude -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/apic.c -o build/apic.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/kernel -Isrc/kernel/hal/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -D__PUREOS__ -DACPI_USE_LOCAL_CACHE -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/acpi.c -o build/acpi.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/kernel/acpica_clean/source/include
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -D__PUREOS__ -DACPI_USE_LOCAL_CACHE -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/acpi_ec.c -o build/acpi_ec.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/kernel/acpica_clean/source/include
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -D__PUREOS__ -DACPI_USE_LOCAL_CACHE -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/acpi_battery.c -o build/acpi_battery.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/kernel/acpica_clean/source/include
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -D__PUREOS__ -DACPI_USE_LOCAL_CACHE -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/acpi_osl.c -o build/acpi_osl.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/kernel/acpica_clean/source/include
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/kernel.c -o build/kernel.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/gui -Isrc/drivers
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/paging.c -o build/paging.o -Iinclude -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/isr.c -o build/isr.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/idt.c -o build/idt.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/gdt.c -o build/gdt.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/kernel/hal/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/pic.c -o build/pic.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/vm.c -o build/vm.o -Iinclude -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/shell/shell.c -o build/shell.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/fs -Isrc/apps/mail
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/vfs.c -o build/vfs.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/crash.c -o build/crash.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/gui -Isrc/drivers -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%
D:\nasm\nasm.exe -f elf64 src/kernel/hal/syscall_entry.asm -o build/syscall_entry_asm.o
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/net_core.c -o build/net_core.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/net -Isrc/net/lwip/src/include -Isrc/net/lwip_port
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/adblock.c -o build/adblock.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/net
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/vfs_cache.c -o build/vfs_cache.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs -Isrc/drivers
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/page_cache.c -o build/page_cache.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs -Isrc/drivers
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/ramfs.c -o build/ramfs.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/syscall.c -o build/syscall.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs -Isrc/drivers
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/signal.c -o build/signal.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs -Isrc/drivers
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/ipc.c -o build/ipc.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs -Isrc/drivers -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/purewm.c -o build/purewm.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs -Isrc/drivers -Isrc/gui -Isrc/net
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/futex.c -o build/futex.o -Iinclude -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/net/unix_sock.c -o build/unix_sock.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs -Isrc/net
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/memfd.c -o build/memfd.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/memmap.c -o build/memmap.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/early_memblock.c -o build/early_memblock.o -Iinclude -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/buddy.c -o build/buddy.o -Iinclude -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/elf.c -o build/elf.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs -Isrc/apps
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/compositor.c -o build/compositor.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/gui -Isrc/drivers
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/hal/gfx_device.c -o build/gfx_device.o -Iinclude -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/bga.c -o build/bga.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/lfb_driver.c -o build/lfb_driver.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/vmsvga.c -o build/vmsvga.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/desktop.c -o build/desktop.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/window.c -o build/window.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/gui -Isrc/drivers
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/simd.c -o build/simd.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/gfx_2d.c -o build/gfx_2d.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/terminal.c -o build/terminal.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui -Isrc/apps
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/editor.c -o build/editor.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui -Isrc/apps
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/photos.c -o build/photos.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/ttf_font.c -o build/ttf_font.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/gui -Isrc/lib
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/fat.c -o build/fat.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/fs.c -o build/fs.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/pipe.c -o build/pipe.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/lockscreen.c -o build/lockscreen.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/shellbar_color.c -o build/shellbar_color.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/taskbar.c -o build/taskbar.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/hudmenu.c -o build/hudmenu.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui -Isrc/fs -Isrc/lib
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/keyboard.c -o build/keyboard.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/mouse.c -o build/mouse.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/timer.c -o build/timer.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/action_center.c -o build/action_center.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -DPUREOS_OS_OWNS_XHCI -c src/drivers/pci.c -o build/pci.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/ata.c -o build/ata.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/disk.c -o build/disk.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/ahci.c -o build/ahci.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/nvme.c -o build/nvme.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/ac97.c -o build/ac97.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/sound/audio.c -o build/audio.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/sound/hda.c -o build/hda.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/mp3.c -o build/mp3.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/song_player.c -o build/song_player.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/usb/uhci.c -o build/uhci.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers/usb
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/usb/usb.c -o build/usb.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers/usb
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/usb/uvc.c -o build/uvc.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers/usb
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/usb/ohci.c -o build/ohci.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers/usb
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/usb/mtp.c -o build/mtp.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers/usb -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/notification.c -o build/notification.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/purepoint.c -o build/purepoint.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui -Isrc/fs
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/bluetooth/bt_core.c -o build/bt_core.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers/bluetooth
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/wifi.c -o build/wifi.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/settings.c -o build/settings.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/gui/startmenu.c -o build/startmenu.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/anim.c -o build/anim.o -Iinclude -Isrc/kernel -Isrc/kernel/hal
if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/apps/explorer.c -o build/explorer.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers -Isrc/gui -Isrc/fs -Isrc/apps
if %errorlevel% neq 0 exit /b %errorlevel%


echo Building Rust components...
cd rust
cargo build --release --target-dir %TEMP%\pureos_rust_build
if %errorlevel% neq 0 (
    echo Rust build FAILED!
    cd ..
    exit /b %errorlevel%
)
cd ..

.\tools\bin\x86_64-elf-ld.exe -T linker.ld -o build/kernel.bin build/pure_kernel.o build/isr_stubs.o build/idt_load.o build/gdt_flush.o build/trampoline.o build/setjmp.o build/kernel.o build/screenshot_core.o build/gdt.o build/cpu.o build/cpu_power.o build/smp.o build/mem.o build/memmap.o build/early_memblock.o build/buddy.o build/pic.o build/idt.o build/isr.o build/crash.o build/hang.o build/vga.o build/bga.o build/lfb_driver.o build/vmsvga.o build/svga3d.o build/vmsvga3d.o build/font.o build/font16_aa.o build/ttf_font.o build/ports.o build/keyboard.o build/mouse.o build/timer.o build/rtc.o build/ata.o build/disk.o build/speaker.o build/pcnet.o build/virtio_net.o build/virtio_queue.o build/virtio_pci.o build/virtio_gpu.o build/pci.o build/ahci.o build/nvme.o build/es1370.o build/ac97.o build/audio.o build/hda.o build/camera.o build/uhci.o build/ohci.o build/usb.o build/uvc.o build/mtp.o build/bt_core.o build/wav.o build/mp3.o build/wifi.o build/blitter.o build/hal.o build/string.o build/simd.o build/gfx_2d.o build/gfx_device.o build/gfx_2d_test.o build/profiler.o build/random.o build/base64.o build/math.o build/tinyexpr.o build/stdio_wrapper.o build/acpi.o build/acpi_ec.o build/acpi_battery.o build/acpi_osl.o build/apic.o build/window.o build/anim.o build/compositor.o build/desktop.o build/apps.o build/ctxmenu.o build/task.o build/sched.o build/clipboard.o build/dragdrop.o build/syscall.o build/signal.o build/ipc.o build/purewm.o build/futex.o build/unix_sock.o build/memfd.o build/syscall_entry_asm.o build/mail_core.o build/mail_storage.o build/mail_app.o build/image.o build/paging.o build/vm.o build/elf.o build/shell.o build/ramfs.o build/fat.o build/partition.o build/fs.o build/vfs.o build/devfs.o build/pipe.o build/ext2.o build/procfs.o build/vfs_cache.o build/page_cache.o build/terminal.o build/pong.o build/hillclimb.o build/autocomplete.o build/calculator.o build/paint.o build/filemgr.o build/explorer.o build/song_player.o build/explorer_icons.o build/editor.o build/camera_app.o build/lockscreen.o build/taskmgr.o build/photos.o build/purepoint.o build/taskbar.o build/action_center.o build/notification.o build/shellbar_color.o build/startmenu.o build/sysmenu.o build/sysmon.o build/hudmenu.o build/settings.o build/config.o build/theme.o build/workspace.o build/video_dev.o build/video_h264.o build/videoplayer.o build/dom.o build/css.o build/layout.o build/browser_container.o build/js.o build/cairo_quickjs_stubs.o build/browser.o build/chat.o build/phone.o build/audio_recv_test.o build/recorder.o build/pureshare.o build/qrcodegen.o build/net_core.o build/arp.o build/ipv4.o build/udp.o build/tcp.o build/dns.o build/smtp.o build/http.o build/adblock.o build/tls.o build/dhcp.o build/test_simple.o build/tests.o build/panic.o build/debug.o build/bootlog.o build/wallpaper_blobs.o build/mupdf_stubs.o build/pdfreader.o build/fonts.o build/ui_layout.o build/eastl_bridge.o build/allocator_eastl.o build/eastl_assert.o build/eastl_string.o build/numeric_limits.o build/red_black_tree.o build/hashtable.o build/libquickjs_k.a build/libcairo_k.a build/libpixman_k.a build/h264bsd.a build/mupdf.a build/lwip.a build/bearssl.a build/speexdsp.a build/litehtml.a build/libacpica.a %TEMP%\pureos_rust_build\x86_64-unknown-none\release\libpureos_rust.a --oformat binary

if %errorlevel% neq 0 exit /b %errorlevel%
.\tools\bin\x86_64-elf-ld.exe -T linker.ld -o build/kernel.elf build/pure_kernel.o build/isr_stubs.o build/idt_load.o build/gdt_flush.o build/trampoline.o build/setjmp.o build/kernel.o build/screenshot_core.o build/gdt.o build/cpu.o build/cpu_power.o build/smp.o build/mem.o build/memmap.o build/early_memblock.o build/buddy.o build/pic.o build/idt.o build/isr.o build/crash.o build/hang.o build/vga.o build/bga.o build/lfb_driver.o build/vmsvga.o build/svga3d.o build/vmsvga3d.o build/font.o build/font16_aa.o build/ttf_font.o build/ports.o build/keyboard.o build/mouse.o build/timer.o build/rtc.o build/ata.o build/disk.o build/speaker.o build/pcnet.o build/virtio_net.o build/virtio_queue.o build/virtio_pci.o build/virtio_gpu.o build/pci.o build/ahci.o build/nvme.o build/es1370.o build/ac97.o build/audio.o build/hda.o build/camera.o build/uhci.o build/ohci.o build/usb.o build/uvc.o build/mtp.o build/bt_core.o build/wav.o build/mp3.o build/wifi.o build/blitter.o build/hal.o build/string.o build/simd.o build/gfx_2d.o build/gfx_device.o build/gfx_2d_test.o build/profiler.o build/random.o build/base64.o build/math.o build/tinyexpr.o build/stdio_wrapper.o build/acpi.o build/acpi_ec.o build/acpi_battery.o build/acpi_osl.o build/apic.o build/window.o build/anim.o build/compositor.o build/desktop.o build/apps.o build/ctxmenu.o build/task.o build/sched.o build/clipboard.o build/dragdrop.o build/syscall.o build/signal.o build/ipc.o build/purewm.o build/futex.o build/unix_sock.o build/memfd.o build/syscall_entry_asm.o build/mail_core.o build/mail_storage.o build/mail_app.o build/image.o build/paging.o build/vm.o build/elf.o build/shell.o build/ramfs.o build/fat.o build/partition.o build/fs.o build/vfs.o build/devfs.o build/pipe.o build/ext2.o build/procfs.o build/vfs_cache.o build/page_cache.o build/terminal.o build/pong.o build/hillclimb.o build/autocomplete.o build/calculator.o build/paint.o build/filemgr.o build/explorer.o build/song_player.o build/explorer_icons.o build/editor.o build/camera_app.o build/lockscreen.o build/taskmgr.o build/photos.o build/purepoint.o build/taskbar.o build/action_center.o build/notification.o build/shellbar_color.o build/startmenu.o build/sysmenu.o build/sysmon.o build/hudmenu.o build/settings.o build/config.o build/theme.o build/workspace.o build/video_dev.o build/video_h264.o build/videoplayer.o build/dom.o build/css.o build/layout.o build/browser_container.o build/js.o build/cairo_quickjs_stubs.o build/browser.o build/chat.o build/phone.o build/audio_recv_test.o build/recorder.o build/pureshare.o build/qrcodegen.o build/net_core.o build/arp.o build/ipv4.o build/udp.o build/tcp.o build/dns.o build/smtp.o build/http.o build/adblock.o build/tls.o build/dhcp.o build/test_simple.o build/tests.o build/panic.o build/debug.o build/bootlog.o build/wallpaper_blobs.o build/mupdf_stubs.o build/pdfreader.o build/fonts.o build/ui_layout.o build/eastl_bridge.o build/allocator_eastl.o build/eastl_assert.o build/eastl_string.o build/numeric_limits.o build/red_black_tree.o build/hashtable.o build/libquickjs_k.a build/libcairo_k.a build/libpixman_k.a build/h264bsd.a build/mupdf.a build/lwip.a build/bearssl.a build/speexdsp.a build/litehtml.a build/libacpica.a %TEMP%\pureos_rust_build\x86_64-unknown-none\release\libpureos_rust.a
if %errorlevel% neq 0 exit /b %errorlevel%

copy /b build\boot_sect.bin + build\stage2.bin + build\kernel.bin os-image.bin
if %errorlevel% neq 0 exit /b %errorlevel%

python make_debug_disk.py
if %errorlevel% neq 0 exit /b %errorlevel%

python make_uefi_disk.py
if %errorlevel% neq 0 exit /b %errorlevel%

copy /Y pureos.img pureos_boot.img
copy /Y pure_data.img pureos_nvme.img

echo Kernel Rebuild Successful!
