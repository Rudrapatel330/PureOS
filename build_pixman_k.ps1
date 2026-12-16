$ErrorActionPreference = "Stop"

$BUILD_DIR = "build\pixman_k"
if (!(Test-Path -Path $BUILD_DIR)) {
    New-Item -ItemType Directory -Force -Path $BUILD_DIR | Out-Null
}

$GCC = ".\tools\bin\x86_64-elf-gcc.exe"
$AR  = ".\tools\bin\x86_64-elf-ar.exe"

$INCLUDES = "-I pixman-0.42.2/pixman -I musl-1.2.5/include"
$CFLAGS = "-std=gnu11 -ffreestanding -mno-red-zone -mno-mmx -mcmodel=large -O2 -DHAVE_CONFIG_H $INCLUDES"

$sources = @(
    "pixman.c",
    "pixman-access.c",
    "pixman-access-accessors.c",
    "pixman-bits-image.c",
    "pixman-combine32.c",
    "pixman-combine-float.c",
    "pixman-conical-gradient.c",
    "pixman-filter.c",
    "pixman-x86.c",
    "pixman-arm.c",
    "pixman-ppc.c",
    "pixman-mips.c",
    "pixman-edge.c",
    "pixman-edge-accessors.c",
    "pixman-fast-path.c",
    "pixman-glyph.c",
    "pixman-general.c",
    "pixman-gradient-walker.c",
    "pixman-image.c",
    "pixman-implementation.c",
    "pixman-linear-gradient.c",
    "pixman-matrix.c",
    "pixman-noop.c",
    "pixman-radial-gradient.c",
    "pixman-region16.c",
    "pixman-region32.c",
    "pixman-solid-fill.c",
    "pixman-timer.c",
    "pixman-trap.c",
    "pixman-utils.c"
)

Write-Host "Compiling $($sources.Count) Pixman sources with mcmodel=large..." -ForegroundColor Cyan

$success = 0
$failed = 0

foreach ($srcFile in $sources) {
    $src = "pixman-0.42.2\pixman\$srcFile"
    $obj = "$BUILD_DIR\" + [System.IO.Path]::GetFileNameWithoutExtension($srcFile) + ".o"

    if (!(Test-Path $obj) -or (Get-Item $src).LastWriteTime -gt (Get-Item $obj).LastWriteTime) {
        $p = Start-Process $GCC -ArgumentList "$CFLAGS -c `"$src`" -o `"$obj`"" -NoNewWindow -Wait -PassThru
        if ($p.ExitCode -eq 0) {
            $success++
        } else {
            $failed++
            Write-Host "Failed: $srcFile" -ForegroundColor Yellow
        }
    } else {
        $success++
    }
}

Write-Host "Compiled: $success, Failed: $failed" -ForegroundColor Green

Write-Host "Archiving objects into build\libpixman_k.a..." -ForegroundColor Cyan
if (Test-Path "build\libpixman_k.a") {
    Remove-Item "build\libpixman_k.a"
}

$rsp = "$BUILD_DIR\objs.rsp"
$existingObjs = Get-ChildItem "$BUILD_DIR\*.o" | ForEach-Object { $_.FullName.Replace('\', '/') }
[System.IO.File]::WriteAllLines($rsp, $existingObjs)

$arProc = Start-Process $AR -ArgumentList "rcs build\libpixman_k.a `@$rsp" -NoNewWindow -Wait -PassThru
if ($arProc.ExitCode -ne 0) {
    Write-Error "AR failed"
    exit 1
}

$size = (Get-Item "build\libpixman_k.a").Length
Write-Host "SUCCESS: build\libpixman_k.a created ($size bytes)!" -ForegroundColor Green
