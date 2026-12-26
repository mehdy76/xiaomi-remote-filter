# Installs the package of an extracted archive, checks the signature, then removes it all.
# With or without the remote. Needs an administrator, and the filter not to be installed.
#Requires -RunAsAdministrator
param([Parameter(Mandatory)] [string]$Root)
$ErrorActionPreference = 'Stop'
$name = 'xiaomi-remote-filter'

function Get-State {
    $certificates = @(Get-ChildItem Cert:\LocalMachine\Root, Cert:\LocalMachine\TrustedPublisher, Cert:\LocalMachine\My | Where-Object Subject -eq "CN=$name")
    $drivers = @(Get-ChildItem "$env:windir\INF\oem*.inf" | Where-Object { Select-String -Path $_.FullName -Pattern "$name.cat" -SimpleMatch -Quiet })
    $keys = @($certificates | Where-Object HasPrivateKey)
    "certificates=$($certificates.Count) keys=$($keys.Count) drivers=$($drivers.Count)"
}
function Assert-State($step, $expected) {
    $state = Get-State
    Write-Output "${step}: $state"
    if ($state -ne $expected) { throw "${step}: expected $expected" }
}

Assert-State 'Before' 'certificates=0 keys=0 drivers=0'
& "$Root\install.ps1"
Assert-State 'Installed' 'certificates=2 keys=0 drivers=1'
# Windows itself checked the other files against the catalog, or it would not have installed them.
$signature = Get-AuthenticodeSignature "$Root\package\$name.cat"
Write-Output "Catalog: $($signature.Status), $($signature.SignerCertificate.Subject)"
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -ne "CN=$name") { throw 'The catalog is not signed as expected' }
& "$Root\uninstall.ps1"
Assert-State 'Uninstalled' 'certificates=0 keys=0 drivers=0'
Write-Output 'PASSED'
$global:LASTEXITCODE = 0
