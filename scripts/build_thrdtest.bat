@echo off
echo ==============================================
echo Building PureOS pthread test (thrdtest.exe)...
echo ==============================================

echo [1/3] Compiling thrdtest.c with musl libc headers...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -O2 -I.\musl-1.2.5\include -Isrc\lib -c src/apps/thrdtest.c -o build/thrdtest.o
if %errorlevel% neq 0 (
    echo Error compiling thrdtest.c
    exit /b %errorlevel%
)

echo [2/3] Compiling libpure.o and linking thrdtest.exe with libmusl.a...
.\tools\bin\x86_64-elf-gcc.exe -std=gnu11 -ffreestanding -mno-red-zone -O2 -D_XOPEN_SOURCE=700 -I./musl-1.2.5/arch/x86_64 -I./musl-1.2.5/arch/generic -I./musl-1.2.5/src/include -I./musl-1.2.5/src/internal -I./musl-1.2.5/include -c musl-1.2.5/crt/crt1.c -o build/crt1.o
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -O2 -Wall -Iinclude -Isrc\lib -c src/lib/libpure.c -o build/libpure.o
if %errorlevel% neq 0 (
    echo Error compiling libpure.c
    exit /b %errorlevel%
)
.\tools\bin\x86_64-elf-gcc.exe -nostdlib -T src/lib/user.ld build/crt1.o build/thrdtest.o build/libpure.o build/libmusl.a .\tools\lib\gcc\x86_64-elf\15.2.0\no-red-zone\libgcc.a -o build/thrdtest.exe
if %errorlevel% neq 0 (
    echo Error linking thrdtest.exe
    exit /b %errorlevel%
)

echo [3/3] Patching OS/ABI byte to 0x03 (Linux) and uploading...
python -c "with open('build/thrdtest.exe', 'r+b') as f: f.seek(7); f.write(b'\x03')"
python upload_pdf.py build\thrdtest.exe

echo ==============================================
echo thrdtest.exe built and uploaded successfully!
echo ==============================================
