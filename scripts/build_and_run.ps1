Write-Host "Building the OS..."
cmd /c build.bat
if ($LASTEXITCODE -ne 0) {
    Write-Host "Build failed!" -ForegroundColor Red
    exit $LASTEXITCODE
}

$timestamp = (Get-Date).ToString("yyyyMMdd_HHmmss")
$vdiFile = "pureos_$timestamp.vdi"

Write-Host "`nConverting to new VDI: $vdiFile..."
& "C:\Program Files\Oracle\VirtualBox\VBoxManage.exe" convertfromraw "pureos.img" $vdiFile --format VDI
if ($LASTEXITCODE -ne 0) {
    Write-Host "VDI conversion failed!" -ForegroundColor Red
    exit $LASTEXITCODE
}

Write-Host "`nUpdating VirtualBox..."
.\update_vbox_disk.ps1 -VMName "pure_os" -NewVdiFile $vdiFile
if ($LASTEXITCODE -ne 0) {
    Write-Host "VirtualBox update failed!" -ForegroundColor Red
    exit $LASTEXITCODE
}

Write-Host "`nSUCCESS! Please boot the VM now." -ForegroundColor Green
