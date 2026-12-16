@echo off
echo ==============================================
echo Building PureOS Modern DOM Test (domtest.exe)...
echo ==============================================

echo [1/3] Compiling domtest.c with musl and QuickJS headers...
.\tools\bin\x86_64-elf-gcc.exe -std=gnu11 -ffreestanding -mno-red-zone -O2 -I.\musl-1.2.5\include -I.\src\lib\quickjs -c src/apps/domtest.c -o build/domtest.o
if %errorlevel% neq 0 (
    echo Error compiling domtest.c
    exit /b %errorlevel%
)

echo [2/3] Compiling crt1.o and linking domtest.exe with libquickjs.a and libmusl.a...
.\tools\bin\x86_64-elf-gcc.exe -std=gnu11 -ffreestanding -mno-red-zone -O2 -D_XOPEN_SOURCE=700 -I./musl-1.2.5/arch/x86_64 -I./musl-1.2.5/arch/generic -I./musl-1.2.5/src/include -I./musl-1.2.5/src/internal -I./musl-1.2.5/include -c musl-1.2.5/crt/crt1.c -o build/crt1.o

.\tools\bin\x86_64-elf-gcc.exe -nostdlib -T src/lib/user.ld build/crt1.o build/domtest.o build/libpure.o build/libquickjs.a build/libmusl.a .\tools\lib\gcc\x86_64-elf\15.2.0\no-red-zone\libgcc.a -o build/domtest.exe
if %errorlevel% neq 0 (
    echo Error linking domtest.exe
    exit /b %errorlevel%
)

echo [3/3] Patching OS/ABI byte to 0x03 (Linux) and uploading...
python -c "with open('build/domtest.exe', 'r+b') as f: f.seek(7); f.write(b'\x03')"
python upload_pdf.py build\domtest.exe

echo ==============================================
echo domtest.exe built and uploaded successfully!
echo ==============================================
