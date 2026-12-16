with open('build.bat', 'r') as f:
    content = f.read()

# Add compile commands
compile_lfb = '.\\tools\\bin\\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/drivers/lfb_driver.c -o build/lfb_driver.o -Iinclude -Isrc/drivers -Isrc/kernel -Isrc/kernel/hal\nif %errorlevel% neq 0 exit /b %errorlevel%\n\n'
compile_memmap = '.\\tools\\bin\\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/kernel/memmap.c -o build/memmap.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/drivers\nif %errorlevel% neq 0 exit /b %errorlevel%\n\n'
compile_partition = '.\\tools\\bin\\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -mno-mmx -O2 -Wall -Wextra -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -mcmodel=large -c src/fs/partition.c -o build/partition.o -Iinclude -Isrc/kernel -Isrc/kernel/hal -Isrc/fs\nif %errorlevel% neq 0 exit /b %errorlevel%\n\n'
compile_boot = 'echo Compiling UEFI Bootloader...\nx86_64-w64-mingw32-gcc -mno-red-zone -mwindows -e efi_main -nostdlib "-Wl,--subsystem,10" src/boot/uefi/boot.c -o build/BOOTX64.EFI\nif %errorlevel% neq 0 exit /b %errorlevel%\n\n'

content = content.replace('echo Compiling Drivers/Utils...', 'echo Compiling Drivers/Utils...\n' + compile_lfb + compile_memmap + compile_partition + compile_boot)

# Add to linker
content = content.replace('build/bga.o build/vmsvga.o', 'build/bga.o build/lfb_driver.o build/vmsvga.o')
content = content.replace('build/fat.o build/fs.o', 'build/fat.o build/partition.o build/fs.o')
content = content.replace('build/mem.o build/pic.o', 'build/mem.o build/memmap.o build/pic.o')

# Add UEFI disk script
uefi_disk = 'echo Creating UEFI Debug Disk (pureos_uefi.img)...\npython make_uefi_disk.py\nif %errorlevel% neq 0 exit /b %errorlevel%\n'
content = content.replace('echo Creating Debug Disk (pureos.img)...', uefi_disk + '\necho Creating Debug Disk (pureos.img)...')

with open('build.bat', 'w') as f:
    f.write(content)
