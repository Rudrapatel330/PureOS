param([Parameter(Mandatory)]$N, [int]$Cpus = 1)
$V="C:\Program Files\Oracle\VirtualBox\VBoxManage.exe"
$VM="pure_os_efi"
$BOOT="$PWD\${N}_uefi_boot.vdi"
$NVME="$PWD\${N}_uefi_nvme.vdi"

# Convert the dual-boot image into VDI disks
& $V convertfromraw "$PWD\pureos_uefi.img" "$BOOT" --format VDI
& $V convertfromraw "$PWD\pureos_uefi.img" "$NVME" --format VDI

# Remove any previous EFI test VM
& $V unregistervm "$VM" --delete 2>$null
Remove-Item -EA 0 "$PWD\pure_os_efi.vbox"

# Create a fresh EFI VM mirroring the BIOS VM's core settings.
# NOTE: VBox EFI firmware crashes under the NEM/Hyper-V backend with >1 vCPU
# (see virtualbox.org ticket #19352), so default to a single CPU.
& $V createvm --name "$VM" --ostype Other_64 --register
& $V modifyvm "$VM" --firmware efi --chipset piix3 --memory 1024 --cpus $Cpus --vram 128 `
    --acpi on --ioapic on --hpet off --longmode on --pae on `
    --nic1 nat --nictype1 Am79C973 `
    --uart1 0x3F8 4 --uartmode1 file "$PWD\uefi_logs.txt"
& $V storagectl "$VM" --name "PIIX4" --add ide --controller PIIX4 --portcount 2 --bootable on
& $V storagectl "$VM" --name "NVMe" --add pcie --controller NVMe --portcount 1 --bootable on
& $V storageattach "$VM" --storagectl "PIIX4" --port 0 --device 0 --type hdd --medium "$BOOT"
& $V storageattach "$VM" --storagectl "NVMe" --port 0 --device 0 --type hdd --medium "$NVME"
Write-Host "DONE! EFI test VM '$VM' created. Serial -> $PWD\uefi_logs.txt" -ForegroundColor Green
