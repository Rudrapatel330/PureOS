$ErrorActionPreference = "Stop"

$BUILD_DIR = "build\musl"
if (!(Test-Path -Path $BUILD_DIR)) {
    New-Item -ItemType Directory -Force -Path $BUILD_DIR | Out-Null
}

$GCC = ".\tools\bin\x86_64-elf-gcc.exe"
$AR  = ".\tools\bin\x86_64-elf-ar.exe"

$INCLUDES = "-Imusl-1.2.5\arch\x86_64 -Imusl-1.2.5\arch\generic -Imusl-1.2.5\src\include -Imusl-1.2.5\src\internal -Imusl-1.2.5\include"
$CFLAGS = "-std=gnu11 -ffreestanding -mno-red-zone -O2 -D_XOPEN_SOURCE=700 $INCLUDES"

$modules = @(
    "string", "ctype", "stdlib", "stdio", "math", "complex",
    "locale", "multibyte", "prng", "time", "env", "errno",
    "mman", "network", "select", "thread", "unistd",
    "fcntl", "stat", "dirent", "conf", "exit", "signal", "ipc", "misc",
    "internal", "malloc", "malloc\mallocng"
)

$all_files = @()
foreach ($m in $modules) {
    $p = "musl-1.2.5\src\$m"
    if (Test-Path $p) {
        $all_files += Get-ChildItem $p -Filter *.c | Where-Object { $_.Name -ne "__set_thread_area.c" }
    }
}
$asm_files = @(
    "musl-1.2.5\src\thread\x86_64\__set_thread_area.s",
    "musl-1.2.5\src\thread\x86_64\clone.s",
    "musl-1.2.5\src\thread\x86_64\syscall_cp.s",
    "musl-1.2.5\src\setjmp\x86_64\setjmp.s",
    "musl-1.2.5\src\setjmp\x86_64\longjmp.s",
    "musl-1.2.5\src\signal\x86_64\restore.s"
)

Write-Host "Found $($all_files.Count) C files in musl modules." -ForegroundColor Cyan

$success = 0
$failed = 0
$objs = @()

foreach ($f in $all_files) {
    $src = $f.FullName
    $mod = Split-Path (Split-Path $src -Parent) -Leaf
    $obj = "$BUILD_DIR\${mod}_" + $f.BaseName + ".o"
    $objs += $obj

    if (!(Test-Path $obj) -or (Get-Item $src).LastWriteTime -gt (Get-Item $obj).LastWriteTime) {
        $p = Start-Process $GCC -ArgumentList "$CFLAGS -c `"$src`" -o `"$obj`"" -NoNewWindow -Wait -PassThru
        if ($p.ExitCode -eq 0) {
            $success++
        } else {
            $failed++
            Write-Host "Failed: $($f.Name)" -ForegroundColor Yellow
        }
    } else {
        $success++
    }
}

foreach ($s in $asm_files) {
    $obj = "$BUILD_DIR\" + [System.IO.Path]::GetFileNameWithoutExtension($s) + ".o"
    if (!(Test-Path $obj) -or (Get-Item $s).LastWriteTime -gt (Get-Item $obj).LastWriteTime) {
        $p = Start-Process $GCC -ArgumentList "-c `"$s`" -o `"$obj`"" -NoNewWindow -Wait -PassThru
    }
}

Write-Host "Compiled: $success, Failed: $failed" -ForegroundColor Green

Write-Host "Archiving objects into build\libmusl.a..." -ForegroundColor Cyan
if (Test-Path "build\libmusl.a") {
    Remove-Item "build\libmusl.a"
}

# Write response file for ar
$rsp = "$BUILD_DIR\objs.rsp"
$existingObjs = Get-ChildItem "$BUILD_DIR\*.o" | ForEach-Object { $_.FullName.Replace('\', '/') }
[System.IO.File]::WriteAllLines($rsp, $existingObjs)

$arProc = Start-Process $AR -ArgumentList "rcs build\libmusl.a `@$rsp" -NoNewWindow -Wait -PassThru
if ($arProc.ExitCode -ne 0) {
    Write-Error "AR failed"
    exit 1
}

$size = (Get-Item "build\libmusl.a").Length
Write-Host "SUCCESS: build\libmusl.a created ($size bytes)!" -ForegroundColor Green
