$ErrorActionPreference = "Stop"

$BUILD_DIR = "build\cairo_k"
if (!(Test-Path -Path $BUILD_DIR)) {
    New-Item -ItemType Directory -Force -Path $BUILD_DIR | Out-Null
}

$GCC = ".\tools\bin\x86_64-elf-gcc.exe"
$AR  = ".\tools\bin\x86_64-elf-ar.exe"

$INCLUDES = "-Icairo-1.16.0\src -Ipixman-0.42.2\pixman -Imusl-1.2.5\include"
$CFLAGS = "-std=gnu11 -ffreestanding -mno-red-zone -mno-mmx -mcmodel=large -O2 -DHAVE_CONFIG_H -Wno-attributes -Wno-unused-function $INCLUDES"

$sources = @(
    "cairo-analysis-surface.c",
    "cairo-arc.c",
    "cairo-array.c",
    "cairo-atomic.c",
    "cairo-base64-stream.c",
    "cairo-base85-stream.c",
    "cairo-bentley-ottmann.c",
    "cairo-bentley-ottmann-rectangular.c",
    "cairo-bentley-ottmann-rectilinear.c",
    "cairo-botor-scan-converter.c",
    "cairo-boxes.c",
    "cairo-boxes-intersect.c",
    "cairo-cache.c",
    "cairo-clip.c",
    "cairo-clip-boxes.c",
    "cairo-clip-polygon.c",
    "cairo-clip-region.c",
    "cairo-clip-surface.c",
    "cairo-clip-tor-scan-converter.c",
    "cairo-color.c",
    "cairo-composite-rectangles.c",
    "cairo-compositor.c",
    "cairo-contour.c",
    "cairo-damage.c",
    "cairo-debug.c",
    "cairo-default-context.c",
    "cairo-device.c",
    "cairo-error.c",
    "cairo-fallback-compositor.c",
    "cairo-fixed.c",
    "cairo-font-face.c",
    "cairo-font-face-twin.c",
    "cairo-font-face-twin-data.c",
    "cairo-font-options.c",
    "cairo-freed-pool.c",
    "cairo-freelist.c",
    "cairo-gstate.c",
    "cairo-hash.c",
    "cairo-hull.c",
    "cairo-image-compositor.c",
    "cairo-image-info.c",
    "cairo-image-source.c",
    "cairo-image-surface.c",
    "cairo-line.c",
    "cairo-lzw.c",
    "cairo-mask-compositor.c",
    "cairo-matrix.c",
    "cairo-mempool.c",
    "cairo-mesh-pattern-rasterizer.c",
    "cairo-misc.c",
    "cairo-mono-scan-converter.c",
    "cairo-mutex.c",
    "cairo-no-compositor.c",
    "cairo-observer.c",
    "cairo-output-stream.c",
    "cairo-paginated-surface.c",
    "cairo-path.c",
    "cairo-path-bounds.c",
    "cairo-path-fill.c",
    "cairo-path-fixed.c",
    "cairo-path-in-fill.c",
    "cairo-path-stroke.c",
    "cairo-path-stroke-boxes.c",
    "cairo-path-stroke-polygon.c",
    "cairo-path-stroke-traps.c",
    "cairo-path-stroke-tristrip.c",
    "cairo-pattern.c",
    "cairo-pen.c",
    "cairo-polygon.c",
    "cairo-polygon-intersect.c",
    "cairo-polygon-reduce.c",
    "cairo-raster-source-pattern.c",
    "cairo-recording-surface.c",
    "cairo-rectangle.c",
    "cairo-rectangular-scan-converter.c",
    "cairo-region.c",
    "cairo-rtree.c",
    "cairo-scaled-font.c",
    "cairo-shape-mask-compositor.c",
    "cairo-slope.c",
    "cairo-spans.c",
    "cairo-spans-compositor.c",
    "cairo-spline.c",
    "cairo-stroke-dash.c",
    "cairo-stroke-style.c",
    "cairo-surface.c",
    "cairo-surface-clipper.c",
    "cairo-surface-fallback.c",
    "cairo-surface-observer.c",
    "cairo-surface-offset.c",
    "cairo-surface-snapshot.c",
    "cairo-surface-subsurface.c",
    "cairo-surface-wrapper.c",
    "cairo-time.c",
    "cairo-tor-scan-converter.c",
    "cairo-tor22-scan-converter.c",
    "cairo-toy-font-face.c",
    "cairo-traps.c",
    "cairo-traps-compositor.c",
    "cairo-tristrip.c",
    "cairo-unicode.c",
    "cairo-user-font.c",
    "cairo-version.c",
    "cairo-wideint.c",
    "cairo.c"
)

Write-Host "Compiling $($sources.Count) Cairo core sources with mcmodel=large..." -ForegroundColor Cyan

$success = 0
$failed = 0

foreach ($srcFile in $sources) {
    $src = "cairo-1.16.0\src\$srcFile"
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

Write-Host "Archiving objects into build\libcairo_k.a..." -ForegroundColor Cyan
if (Test-Path "build\libcairo_k.a") {
    Remove-Item "build\libcairo_k.a"
}

$rsp = "$BUILD_DIR\objs.rsp"
$existingObjs = Get-ChildItem "$BUILD_DIR\*.o" | ForEach-Object { $_.FullName.Replace('\', '/') }
[System.IO.File]::WriteAllLines($rsp, $existingObjs)

$arProc = Start-Process $AR -ArgumentList "rcs build\libcairo_k.a `@$rsp" -NoNewWindow -Wait -PassThru
if ($arProc.ExitCode -ne 0) {
    Write-Error "AR failed"
    exit 1
}

$size = (Get-Item "build\libcairo_k.a").Length
Write-Host "SUCCESS: build\libcairo_k.a created ($size bytes)!" -ForegroundColor Green
