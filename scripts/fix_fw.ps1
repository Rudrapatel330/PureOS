Get-NetFirewallRule -Action Block | Where-Object { $_.DisplayName -match 'VirtualBox' } | Remove-NetFirewallRule
Get-NetFirewallApplicationFilter | Where-Object { $_.AppName -match 'VirtualBox' } | Get-NetFirewallRule | Where-Object { $_.Action -eq 'Block' } | Remove-NetFirewallRule
New-NetFirewallRule -DisplayName "VirtualBox VM Allow" -Direction Inbound -Program "C:\Program Files\Oracle\VirtualBox\VirtualBoxVM.exe" -Action Allow
