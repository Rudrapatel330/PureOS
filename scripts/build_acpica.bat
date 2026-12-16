@echo off
setlocal EnableDelayedExpansion

set TARGET_DIR=src\kernel\acpica_clean
set BUILD_DIR=build\acpica
set LIB_OUT=build\libacpica.a

if not exist %BUILD_DIR% mkdir %BUILD_DIR%
del /Q %BUILD_DIR%\*.o 2>nul
REM 2. Compile ACPICA Core Components
echo Compiling ACPICA...

set CFLAGS=-ffreestanding -mno-red-zone -m64 -O2 -Wall -Wextra -I%TARGET_DIR%/source/include -fno-pie -fno-stack-protector -mno-mmx -mno-sse -mno-sse2 -D_GNU_SOURCE -D__KERNEL__ -D__PUREOS__ -mcmodel=large -DACPI_USE_LOCAL_CACHE

REM List of components to compile
set COMPONENTS=dispatcher events executer hardware namespace parser resources tables utilities

for %%c in (%COMPONENTS%) do (
    echo Compiling component: %%c
    for %%f in (%TARGET_DIR%\source\components\%%c\*.c) do (
        set "obj_name=%%~nf"
        if "!obj_name!" neq "rsdump" if "!obj_name!" neq "rsdumpinfo" (
            echo  - !obj_name!.o
            .\tools\bin\x86_64-elf-gcc.exe %CFLAGS% -c "%%f" -o "%BUILD_DIR%\!obj_name!.o"
            if !errorlevel! neq 0 exit /b !errorlevel!
        )
    )
)

REM 3. Archive into static library
echo Archiving libacpica.a...
del /Q %LIB_OUT% 2>nul
cd %BUILD_DIR%
for %%F in (*.o) do (
    ..\..\tools\bin\x86_64-elf-ar.exe q ..\libacpica.a "%%F"
    if !errorlevel! neq 0 (
        cd ..\..\
        exit /b !errorlevel!
    )
)
cd ..\..\

echo.
echo ==============================================
echo  ACPICA Library successfully built at:
echo  %LIB_OUT%
echo ==============================================
exit /b 0
