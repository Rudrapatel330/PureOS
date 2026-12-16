param([Parameter(Mandatory)]$N)
$V = "C:\Program Files\Oracle\VirtualBox\VBoxManage.exe"
Set-StrictMode -Version 2.0
Set-Location -Path $PSScriptRoot

# A leftover QEMU keeps pureos_uefi.img open and convertfromraw fails with
# VERR_SHARING_VIOLATION. Stop any stale test instance before converting.
Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 500

function Invoke-VBox {
    param([string[]]$ArgsList, [switch]$ContinueOnError)
    & $V @ArgsList 2>&1 | Out-String | Write-Host
    if ($LASTEXITCODE -ne 0 -and -not $ContinueOnError) {
        Write-Host "FAILED: VBoxManage $($ArgsList -join ' ') (exit $LASTEXITCODE)" -ForegroundColor Red
        exit 1
    }
}

# Write-Host "==> Running build.bat..." -ForegroundColor Cyan
# & ".\build.bat"
# if ($LASTEXITCODE -ne 0) {
#     Write-Host "build.bat failed (exit $LASTEXITCODE)" -ForegroundColor Red
#     exit 1
# }

$img  = "$PWD\pureos_uefi.img"
$boot = "$PWD\${N}_boot.vdi"
$nvme = "$PWD\${N}_nvme.vdi"

Write-Host "==> Configuring pure_os VM (4 CPUs, 4096MB RAM, VBoxSVGA)..." -ForegroundColor Cyan
Invoke-VBox @("modifyvm","pure_os","--cpus","4","--memory","4096","--graphicscontroller","vboxsvga") -ContinueOnError

Write-Host "==> Detaching old disks from pure_os..." -ForegroundColor Cyan
Invoke-VBox @("storageattach","pure_os","--storagectl","PIIX4","--port","0","--device","0","--type","hdd","--medium","none") -ContinueOnError
Invoke-VBox @("storageattach","pure_os","--storagectl","NVMe","--port","0","--device","0","--type","hdd","--medium","none") -ContinueOnError

Write-Host "==> Removing old VDIs..." -ForegroundColor Cyan
Invoke-VBox @("closemedium","disk",$boot,"--delete") -ContinueOnError
Invoke-VBox @("closemedium","disk",$nvme,"--delete") -ContinueOnError
Remove-Item -EA 0 $boot,$nvme

if (-not (Test-Path $img)) {
    Write-Host "Missing $img" -ForegroundColor Red
    exit 1
}

Write-Host "==> Converting $img -> VDIs..." -ForegroundColor Cyan
Invoke-VBox @("convertfromraw",$img,$boot,"--format","VDI")
Invoke-VBox @("convertfromraw",$img,$nvme,"--format","VDI")
if (-not (Test-Path $boot) -or -not (Test-Path $nvme)) {
    Write-Host "convertfromraw produced no VDI files" -ForegroundColor Red
    exit 1
}

Write-Host "==> Attaching to pure_os..." -ForegroundColor Cyan
Invoke-VBox @("storageattach","pure_os","--storagectl","PIIX4","--port","0","--device","0","--type","hdd","--medium",$boot)
Invoke-VBox @("storageattach","pure_os","--storagectl","NVMe","--port","0","--device","0","--type","hdd","--medium",$nvme)

Write-Host "DONE! Deployed $N" -ForegroundColor Green
