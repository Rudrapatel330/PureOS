@echo off
echo ==============================================
echo Building PureOS Cairo 2D Demo App...
echo ==============================================

echo [1/4] Compiling libpure.o...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -O2 -Wall -Iinclude -Isrc\lib -c src/lib/libpure.c -o build/libpure.o
if %errorlevel% neq 0 (
    echo Error compiling libpure.c
    exit /b %errorlevel%
)

echo [2/4] Compiling cairo_demo.c...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -O2 -Iinclude -Isrc\lib -I.\cairo-1.16.0\src -I.\pixman-0.42.2\pixman -I.\musl-1.2.5\include -c src/apps/cairo_demo.c -o build/cairo_demo.o
if %errorlevel% neq 0 (
    echo Error compiling cairo_demo.c
    exit /b %errorlevel%
)

echo [3/4] Linking cairo.exe...
.\tools\bin\x86_64-elf-gcc.exe -nostdlib -T src/lib/user.ld build/crt1.o build/cairo_demo.o build/libpure.o build/libcairo.a build/libpixman.a build/libmusl.a .\tools\lib\gcc\x86_64-elf\15.2.0\no-red-zone\libgcc.a -o build/cairo.exe
if %errorlevel% neq 0 (
    echo Error linking cairo.exe
    exit /b %errorlevel%
)
python -c "with open('build/cairo.exe', 'r+b') as f: f.seek(7); f.write(b'\x03')"

copy /Y build\cairo.exe build\cairo_demo.exe >nul
copy /Y build\cairo.exe build\cairo_de.exe >nul
copy /Y build\cairo.exe build\cario.exe >nul
copy /Y build\cairo.exe build\cario_de.exe >nul

echo [4/4] Uploading executables to disk images...
python upload_pdf.py build\cairo.exe
python upload_pdf.py build\cairo_de.exe
python upload_pdf.py build\cario_de.exe

echo ==============================================
echo Cairo Demo built and deployed successfully!
echo ==============================================
