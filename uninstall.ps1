# Removes the package and its certificate. Windows then puts its own driver back.
#Requires -RunAsAdministrator
$ErrorActionPreference = 'Stop'
$name = 'xiaomi-remote-filter'
$restartNeeded = 3010
$failed = $false
Get-ChildItem "$env:windir\INF\oem*.inf" | Where-Object { Select-String -Path $_.FullName -Pattern "CatalogFile = $name.cat" -SimpleMatch -Quiet } | ForEach-Object {
    pnputil /delete-driver $_.Name /uninstall
    if ($LASTEXITCODE -notin 0, $restartNeeded) { $failed = $true }
}
Get-ChildItem Cert:\LocalMachine\Root, Cert:\LocalMachine\TrustedPublisher, Cert:\LocalMachine\My | Where-Object Subject -eq "CN=$name" | Remove-Item
pnputil /scan-devices
if ($failed) { throw 'A package could not be removed, see above' }
Write-Output 'Uninstalled.'
