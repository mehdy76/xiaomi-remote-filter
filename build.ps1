# Compiles the filter and prepares its unsigned package, and the archive of a release, in build.
# Installs nothing.
param([ValidatePattern('^\d+\.\d+\.\d+$')] [string]$Version = '0.0.1') # Windows refuses 0.0.0
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$kits = "${env:ProgramFiles(x86)}\Windows Kits\10"
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio Build Tools (C++) not found' }
$msvc = (Get-ChildItem "$vs\VC\Tools\MSVC" | Sort-Object { [version]$_.Name } | Select-Object -Last 1).FullName
$sdk = (Get-ChildItem "$kits\Include" -Directory | Where-Object { Test-Path "$($_.FullName)\km\hidport.h" } | Sort-Object { [version]$_.Name } | Select-Object -Last 1).Name
if (-not $sdk) { throw 'WDK not found' }
$bin = "$msvc\bin\Hostx64\x64"
$out = "$root\build"; $package = "$out\package"
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory $package | Out-Null

function Invoke-Tool($exe) {
    & $exe @args
    if ($LASTEXITCODE -ne 0) { throw "$(Split-Path $exe -Leaf) failed: $LASTEXITCODE" }
}

$includes = "$msvc\include", "$kits\Include\$sdk\ucrt", "$kits\Include\$sdk\um", "$kits\Include\$sdk\shared", "$kits\Include\$sdk\winrt", "$kits\Include\wdf\umdf\2.15", "$kits\Include\$sdk\km" | ForEach-Object { "/external:I$_" }
Invoke-Tool "$bin\cl.exe" /nologo /c /analyze /analyze:external- /W4 /WX /external:W0 /O2 /GS /guard:cf /MT /DUNICODE /D_UNICODE /D_AMD64_ /DUMDF_DRIVER /DUMDF_VERSION_MAJOR=2 /DUMDF_VERSION_MINOR=15 /DWINVER=0x0A00 /D_WIN32_WINNT=0x0A00 @includes "/Fo$out\\" "$root\driver\filter.c" "$root\driver\microphone.c"
$libs = "$msvc\lib\x64", "$kits\Lib\$sdk\ucrt\x64", "$kits\Lib\$sdk\um\x64", "$kits\Lib\wdf\umdf\x64\2.15" | ForEach-Object { "/LIBPATH:$_" }
Invoke-Tool "$bin\link.exe" /nologo /DLL /WX /MACHINE:X64 /guard:cf /DYNAMICBASE /NXCOMPAT "/OUT:$package\xiaomi-remote-filter.dll" "/IMPLIB:$out\filter.lib" @libs "$out\filter.obj" "$out\microphone.obj" WdfDriverStubUm.lib ntdll.lib advapi32.lib OneCoreUAP.lib
$driverVer = "DriverVer   = $((Get-Date).ToString('MM/dd/yyyy', [cultureinfo]::InvariantCulture)),$Version.0"
(Get-Content "$root\driver\xiaomi-remote-filter.inf") -replace '^DriverVer\s*=.*', $driverVer | Set-Content "$package\xiaomi-remote-filter.inf" -Encoding ascii
$tool = { param($name) (Get-ChildItem "$kits\bin\$sdk", "$kits\Tools\$sdk" -Recurse -Filter $name -ErrorAction SilentlyContinue | Sort-Object { $_.FullName -notmatch 'x64' } | Select-Object -First 1).FullName }
Invoke-Tool (& $tool 'infverif.exe') /v /w "$package\xiaomi-remote-filter.inf"
Invoke-Tool (& $tool 'Inf2Cat.exe') "/driver:$package" /os:10_X64 /uselocaltime

$archive = "$out\xiaomi-remote-filter-$Version.zip"
Compress-Archive $package, "$root\install.ps1", "$root\uninstall.ps1", "$root\tools", "$root\README.md", "$root\LICENSE" $archive
Get-FileHash $archive | Format-List Hash, Path
