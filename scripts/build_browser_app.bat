@echo off
echo ==============================================
echo Building PureOS Modern Browser (browser.exe)...
echo ==============================================

echo [1/4] Compiling libpure.o and crt1.o...
.\tools\bin\x86_64-elf-gcc.exe -ffreestanding -mno-red-zone -O2 -Wall -Iinclude -Isrc\lib -c src/lib/libpure.c -o build/libpure.o
if %errorlevel% neq 0 (
    echo Error compiling libpure.c
    exit /b %errorlevel%
)
if not exist build\crt1.o (
    .\tools\bin\x86_64-elf-gcc.exe -std=gnu11 -ffreestanding -mno-red-zone -O2 -D_XOPEN_SOURCE=700 -I./musl-1.2.5/arch/x86_64 -I./musl-1.2.5/arch/generic -I./musl-1.2.5/src/include -I./musl-1.2.5/src/internal -I./musl-1.2.5/include -c musl-1.2.5/crt/crt1.c -o build/crt1.o
)

echo [2/4] Compiling browser_app.c...
.\tools\bin\x86_64-elf-gcc.exe -std=gnu11 -ffreestanding -mno-red-zone -O2 -Iinclude -Isrc\lib -I.\cairo-1.16.0\src -I.\pixman-0.42.2\pixman -I.\musl-1.2.5\include -I.\src\lib\quickjs -I.\netsurf\libcss\include -I.\netsurf\libwapcaplet\include -I.\netsurf\libparserutils\include -c src/apps/browser_app.c -o build/browser_app.o
if %errorlevel% neq 0 (
    echo Error compiling browser_app.c
    exit /b %errorlevel%
)

echo [3/4] Linking browser.exe with LibCSS, Cairo, Pixman, QuickJS, and musl...
.\tools\bin\x86_64-elf-gcc.exe -nostdlib -T src/lib/user.ld build/crt1.o build/browser_app.o build/libpure.o build/libcss.a build/libcairo.a build/libpixman.a build/libquickjs.a build/libmusl.a .\tools\lib\gcc\x86_64-elf\15.2.0\no-red-zone\libgcc.a -o build/browser.exe
if %errorlevel% neq 0 (
    echo Error linking browser.exe
    exit /b %errorlevel%
)

echo [4/4] Patching OS/ABI byte and uploading to disk images...
python -c "with open('build/browser.exe', 'r+b') as f: f.seek(7); f.write(b'\x03')"

copy /Y build\browser.exe build\pure_browser.exe >nul
copy /Y build\browser.exe build\browser_app.exe >nul

python upload_pdf.py build\browser.exe
python upload_pdf.py build\pure_browser.exe

echo ==============================================
echo browser.exe built and uploaded successfully!
echo ==============================================
