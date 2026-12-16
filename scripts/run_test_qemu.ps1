Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 500

if (Test-Path serial_log_qemu.txt) {
    Remove-Item -Force serial_log_qemu.txt
}

$qemuArgs = @(
    "-m", "4G",
    "-accel", "whpx",
    "-cpu", "qemu64,+smep,+smap,+aes,+pclmulqdq,+sse4.1,+sse4.2",
    "-drive", "file=pureos_boot.img,format=raw,index=0,media=disk",
    "-netdev", "user,id=net0,hostfwd=tcp::8080-:8080",
    "-device", "pcnet,netdev=net0",
    "-vga", "std",
    "-display", "none",
    "-audiodev", "none,id=snd0",
    "-device", "AC97,audiodev=snd0",
    "-serial", "file:serial_log_qemu.txt"
)

Write-Host "Launching QEMU WHPX test runner..."
$proc = Start-Process -FilePath "C:\Program Files\qemu\qemu-system-x86_64.exe" -ArgumentList $qemuArgs -PassThru -NoNewWindow

Start-Sleep -Seconds 28

if (!$proc.HasExited) {
    Write-Host "Stopping QEMU process after 28s test run..."
    Stop-Process -Id $proc.Id -Force
}

Start-Sleep -Milliseconds 500

if (Test-Path serial_log_qemu.txt) {
    Write-Host "QEMU Serial Log Size:" (Get-Item serial_log_qemu.txt).Length
    $lines = Get-Content serial_log_qemu.txt
    $summary = $lines | Select-String -Pattern "TEST SUMMARY|Tests passed|Tests Passed|tests passed|test_unix_ipc|SCM_RIGHTS" -Context 2,5
    if ($summary) {
        $summary | ForEach-Object { $_.Line }
    } else {
        Write-Host "Last 40 lines of serial log:"
        $lines | Select-Object -Last 40
    }
} else {
    Write-Error "serial_log_qemu.txt not found!"
}
