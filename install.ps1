# Signs the package with a new self-signed certificate, trusted on this PC only, and installs it.
# The private key is destroyed right after signing. If anything fails, everything is removed.
#Requires -RunAsAdministrator
$ErrorActionPreference = 'Stop'
$name = 'xiaomi-remote-filter'
$noMoreItems = 259 # pnputil: nothing to update, such as when the remote is not paired yet
$restartNeeded = 3010
$package = "$PSScriptRoot\package", "$PSScriptRoot\build\package" | Where-Object { Test-Path "$_\$name.cat" } | Select-Object -First 1
if (-not $package) { throw 'Package not found: run build.ps1 first' }
if (Get-ChildItem Cert:\LocalMachine\Root, Cert:\LocalMachine\TrustedPublisher | Where-Object Subject -eq "CN=$name") {
    throw 'Already installed: run uninstall.ps1 first'
}

$cert = $null
try {
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject "CN=$name" -CertStoreLocation Cert:\LocalMachine\My -KeyExportPolicy NonExportable -NotAfter (Get-Date).AddYears(1)
    foreach ($storeName in 'Root', 'TrustedPublisher') {
        $store = New-Object Security.Cryptography.X509Certificates.X509Store $storeName, 'LocalMachine'
        $store.Open('ReadWrite')
        $store.Add((New-Object Security.Cryptography.X509Certificates.X509Certificate2 (, $cert.RawData)))
        $store.Close()
    }
    # Signing the catalog is enough: it holds the hashes of the other files.
    $signature = Set-AuthenticodeSignature "$package\$name.cat" $cert -HashAlgorithm SHA256
    if ($signature.Status -ne 'Valid') { throw "Signature: $($signature.StatusMessage)" }
    Remove-Item "Cert:\LocalMachine\My\$($cert.Thumbprint)" -DeleteKey

    pnputil /add-driver "$package\$name.inf" /install
    if ($LASTEXITCODE -notin 0, $noMoreItems, $restartNeeded) { throw "pnputil failed: $LASTEXITCODE" }
} catch {
    $failure = $_
    if ($cert) {
        Remove-Item "Cert:\LocalMachine\My\$($cert.Thumbprint)" -DeleteKey -ErrorAction SilentlyContinue
        & "$PSScriptRoot\uninstall.ps1"
    }
    throw $failure
}
Write-Output 'Installed.'
