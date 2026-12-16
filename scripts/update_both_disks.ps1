param (
    [Parameter(Mandatory=$true)]
    [string]$VMName = "pure_os"
)

$VBoxManage = "C:\Program Files\Oracle\VirtualBox\VBoxManage.exe"
$ImgPath = "$PWD\pureos.img"
$BootVdi = "$PWD\pureos_boot.vdi"
$NvmeVdi = "$PWD\pureos_nvme.vdi"

Write-Host "Creating VirtualBox Disks for NVMe and ATA..."

& $VBoxManage storageattach "$VMName" --storagectl "PIIX4" --port 0 --device 0 --type hdd --medium none 2>$null
& $VBoxManage storageattach "$VMName" --storagectl "NVMe" --port 0 --device 0 --type hdd --medium none 2>$null

& $VBoxManage closemedium disk "$BootVdi" --delete 2>$null
& $VBoxManage closemedium disk "$NvmeVdi" --delete 2>$null
Remove-Item -ErrorAction SilentlyContinue "$BootVdi"
Remove-Item -ErrorAction SilentlyContinue "$NvmeVdi"

& $VBoxManage convertfromraw "$ImgPath" "$BootVdi" --format VDI
& $VBoxManage convertfromraw "$ImgPath" "$NvmeVdi" --format VDI

& $VBoxManage storageattach "$VMName" --storagectl "PIIX4" --port 0 --device 0 --type hdd --medium "$BootVdi"
& $VBoxManage storageattach "$VMName" --storagectl "NVMe" --port 0 --device 0 --type hdd --medium "$NvmeVdi"

Write-Host "SUCCESS! Your VM is fully configured for NVMe!" -ForegroundColor Green
