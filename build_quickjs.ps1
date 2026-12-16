$ErrorActionPreference = "Stop"

$BUILD_DIR = "build"
if (!(Test-Path -Path $BUILD_DIR)) {
    New-Item -ItemType Directory -Force -Path $BUILD_DIR | Out-Null
}

$GCC = ".\tools\bin\x86_64-elf-gcc.exe"
$AR  = ".\tools\bin\x86_64-elf-ar.exe"

$INCLUDES = "-Imusl-1.2.5\include -Isrc\lib\quickjs"
$CFLAGS = "-std=gnu11 -ffreestanding -mno-red-zone -O2 -D_GNU_SOURCE -D__linux__ -Wno-array-bounds -Wno-format-truncation -Wno-infinite-recursion -Wno-builtin-macro-redefined $INCLUDES"

Write-Host "========================================" -ForegroundColor Cyan
Write-Host "Compiling QuickJS ES2023 Javascript Engine..." -ForegroundColor Cyan
Write-Host "========================================" -ForegroundColor Cyan

$sources = @(
    @{ src = "src\lib\quickjs\cutils.c";        obj = "$BUILD_DIR\qjs_cutils.o" },
    @{ src = "src\lib\quickjs\dtoa.c";          obj = "$BUILD_DIR\qjs_dtoa.o" },
    @{ src = "src\lib\quickjs\libregexp.c";     obj = "$BUILD_DIR\qjs_libregexp.o" },
    @{ src = "src\lib\quickjs\libunicode.c";    obj = "$BUILD_DIR\qjs_libunicode.o" },
    @{ src = "src\lib\quickjs\quickjs.c";       obj = "$BUILD_DIR\qjs_quickjs.o" },
    @{ src = "src\lib\quickjs\quickjs-libc.c";  obj = "$BUILD_DIR\qjs_quickjs_libc.o" }
)

foreach ($item in $sources) {
    $src = $item.src
    $obj = $item.obj
    $name = [System.IO.Path]::GetFileName($src)
    Write-Host "  [+] Compiling $name..."
    $p = Start-Process $GCC -ArgumentList "$CFLAGS -c `"$src`" -o `"$obj`"" -NoNewWindow -Wait -PassThru
    if ($p.ExitCode -ne 0) {
        Write-Error "Failed to compile $src (exit $($p.ExitCode))"
        exit $p.ExitCode
    }
}

Write-Host "  [*] Archiving into build\libquickjs.a..." -ForegroundColor Yellow
$objList = ($sources | ForEach-Object { $_.obj }) -join " "
$arProc = Start-Process $AR -ArgumentList "rcs build\libquickjs.a $objList" -NoNewWindow -Wait -PassThru
if ($arProc.ExitCode -ne 0) {
    Write-Error "AR failed (exit $($arProc.ExitCode))"
    exit $arProc.ExitCode
}

$size = (Get-Item "build\libquickjs.a").Length
Write-Host "SUCCESS: build\libquickjs.a created ($size bytes)!" -ForegroundColor Green
