@echo off
setlocal enabledelayedexpansion

echo ==============================================
echo Building NetSurf CSS Engine for PureOS
echo ==============================================

if not exist build\netsurf mkdir build\netsurf
if not exist build\netsurf\wapcaplet mkdir build\netsurf\wapcaplet
if not exist build\netsurf\parserutils mkdir build\netsurf\parserutils
if not exist build\netsurf\css mkdir build\netsurf\css

set CC=.\tools\bin\x86_64-elf-gcc.exe
set AR=.\tools\bin\x86_64-elf-ar.exe

set CFLAGS=-std=c99 -D_DEFAULT_SOURCE -D_GNU_SOURCE -ffreestanding -mno-red-zone -O2 -Wall -Wno-unused-parameter -Wno-unused-function -Wno-missing-field-initializers -Wno-sign-compare -Wno-unused-variable -Wno-implicit-fallthrough -Wno-parentheses

set INCLUDES_COMMON=-I.\musl-1.2.5\include -I.\netsurf\libwapcaplet\include -I.\netsurf\libparserutils\include -I.\netsurf\libcss\include
set INCLUDES_PARSERUTILS=%INCLUDES_COMMON% -I.\netsurf\libparserutils\src
set INCLUDES_CSS=%INCLUDES_COMMON% -I.\netsurf\libcss\src

echo [1/3] Compiling libwapcaplet...
%CC% %CFLAGS% %INCLUDES_COMMON% -c netsurf\libwapcaplet\src\libwapcaplet.c -o build\netsurf\wapcaplet\libwapcaplet.o
if %errorlevel% neq 0 (
    echo Error compiling libwapcaplet
    exit /b %errorlevel%
)

echo [2/3] Compiling libparserutils...
for /r netsurf\libparserutils\src %%f in (*.c) do (
    set REL=%%~nf
    %CC% %CFLAGS% %INCLUDES_PARSERUTILS% -c "%%f" -o "build\netsurf\parserutils\!REL!.o"
    if !errorlevel! neq 0 (
        echo Error compiling %%f
        exit /b !errorlevel!
    )
)

echo [3/3] Compiling libcss...
set /a count=0
for /r netsurf\libcss\src %%f in (*.c) do (
    set /a count+=1
    set REL=%%~nf
    %CC% %CFLAGS% %INCLUDES_CSS% -c "%%f" -o "build\netsurf\css\!count!_!REL!.o"
    if !errorlevel! neq 0 (
        echo Error compiling %%f
        exit /b !errorlevel!
    )
)

echo Creating static library build\libcss.a...
if exist build\libcss.a del /Q build\libcss.a
if exist build\netsurf_objs.txt del /Q build\netsurf_objs.txt
for /r build\netsurf %%o in (*.o) do (
    set OP=%%o
    echo !OP:\=/!>> build\netsurf_objs.txt
)
%AR% rcs build\libcss.a @build\netsurf_objs.txt
if %errorlevel% neq 0 (
    echo Error creating build\libcss.a
    exit /b %errorlevel%
)

echo ==============================================
echo NetSurf LibCSS static library built successfully!
echo Output: build\libcss.a
echo ==============================================
