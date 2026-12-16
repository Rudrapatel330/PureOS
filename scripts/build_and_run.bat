@echo off
echo Building the OS...
call build.bat
if %errorlevel% neq 0 (
    echo Build failed!
    exit /b %errorlevel%
)

echo.
echo Removing old VDI...
powershell -Command "Remove-Item -ErrorAction SilentlyContinue '%~dp0pureos_v1116.vdi'"

echo.
echo Converting to new VDI...
"C:\Program Files\Oracle\VirtualBox\VBoxManage.exe" convertfromraw "%~dp0pureos.img" "%~dp0pureos_v1116.vdi" --format VDI
if %errorlevel% neq 0 (
    echo VDI conversion failed!
    exit /b %errorlevel%
)

echo.
echo Updating VirtualBox...
powershell -ExecutionPolicy Bypass -File "%~dp0update_vbox_disk.ps1" -VMName "pure_os" -NewVdiFile "pureos_v1116.vdi"
if %errorlevel% neq 0 (
    echo VirtualBox update failed!
    exit /b %errorlevel%
)

echo.
echo SUCCESS! Please boot the VM now.
