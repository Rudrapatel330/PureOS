@echo off
REM Build h264bsd as a static library for PureOS
REM This compiles all h264bsd source files into build/h264bsd.a

set CC=.\tools\bin\x86_64-elf-gcc.exe
set AR=.\tools\bin\x86_64-elf-ar.exe
set CFLAGS=-ffreestanding -mno-red-zone -mno-mmx -O2 -mcmodel=large -Wno-implicit-function-declaration -Wno-int-conversion -Wno-incompatible-pointer-types -Isrc/lib/h264bsd/src -Isrc/kernel -Iinclude

set SRCDIR=src\lib\h264bsd\src
set BUILDDIR=build

echo Compiling h264bsd decoder library...

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_byte_stream.c -o %BUILDDIR%/h264bsd_byte_stream.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_cavlc.c -o %BUILDDIR%/h264bsd_cavlc.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_conceal.c -o %BUILDDIR%/h264bsd_conceal.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_deblocking.c -o %BUILDDIR%/h264bsd_deblocking.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_decoder.c -o %BUILDDIR%/h264bsd_decoder.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_dpb.c -o %BUILDDIR%/h264bsd_dpb.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_image.c -o %BUILDDIR%/h264bsd_image.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_inter_prediction.c -o %BUILDDIR%/h264bsd_inter_prediction.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_intra_prediction.c -o %BUILDDIR%/h264bsd_intra_prediction.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_macroblock_layer.c -o %BUILDDIR%/h264bsd_macroblock_layer.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_nal_unit.c -o %BUILDDIR%/h264bsd_nal_unit.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_neighbour.c -o %BUILDDIR%/h264bsd_neighbour.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_pic_order_cnt.c -o %BUILDDIR%/h264bsd_pic_order_cnt.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_pic_param_set.c -o %BUILDDIR%/h264bsd_pic_param_set.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_reconstruct.c -o %BUILDDIR%/h264bsd_reconstruct.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_sei.c -o %BUILDDIR%/h264bsd_sei.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_seq_param_set.c -o %BUILDDIR%/h264bsd_seq_param_set.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_slice_data.c -o %BUILDDIR%/h264bsd_slice_data.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_slice_group_map.c -o %BUILDDIR%/h264bsd_slice_group_map.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_slice_header.c -o %BUILDDIR%/h264bsd_slice_header.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_storage.c -o %BUILDDIR%/h264bsd_storage.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_stream.c -o %BUILDDIR%/h264bsd_stream.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_transform.c -o %BUILDDIR%/h264bsd_transform.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_util.c -o %BUILDDIR%/h264bsd_util.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_vlc.c -o %BUILDDIR%/h264bsd_vlc.o
if %errorlevel% neq 0 exit /b %errorlevel%

%CC% %CFLAGS% -c %SRCDIR%/h264bsd_vui.c -o %BUILDDIR%/h264bsd_vui.o
if %errorlevel% neq 0 exit /b %errorlevel%

echo Creating h264bsd.a static library...
%AR% rcs %BUILDDIR%/h264bsd.a ^
    %BUILDDIR%/h264bsd_byte_stream.o ^
    %BUILDDIR%/h264bsd_cavlc.o ^
    %BUILDDIR%/h264bsd_conceal.o ^
    %BUILDDIR%/h264bsd_deblocking.o ^
    %BUILDDIR%/h264bsd_decoder.o ^
    %BUILDDIR%/h264bsd_dpb.o ^
    %BUILDDIR%/h264bsd_image.o ^
    %BUILDDIR%/h264bsd_inter_prediction.o ^
    %BUILDDIR%/h264bsd_intra_prediction.o ^
    %BUILDDIR%/h264bsd_macroblock_layer.o ^
    %BUILDDIR%/h264bsd_nal_unit.o ^
    %BUILDDIR%/h264bsd_neighbour.o ^
    %BUILDDIR%/h264bsd_pic_order_cnt.o ^
    %BUILDDIR%/h264bsd_pic_param_set.o ^
    %BUILDDIR%/h264bsd_reconstruct.o ^
    %BUILDDIR%/h264bsd_sei.o ^
    %BUILDDIR%/h264bsd_seq_param_set.o ^
    %BUILDDIR%/h264bsd_slice_data.o ^
    %BUILDDIR%/h264bsd_slice_group_map.o ^
    %BUILDDIR%/h264bsd_slice_header.o ^
    %BUILDDIR%/h264bsd_storage.o ^
    %BUILDDIR%/h264bsd_stream.o ^
    %BUILDDIR%/h264bsd_transform.o ^
    %BUILDDIR%/h264bsd_util.o ^
    %BUILDDIR%/h264bsd_vlc.o ^
    %BUILDDIR%/h264bsd_vui.o

if %errorlevel% neq 0 exit /b %errorlevel%

echo h264bsd.a built successfully.
