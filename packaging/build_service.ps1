#requires -Version 7.0
param(
    [string]$BuildPath = 'cmake-build-release',
    [string]$Wix = 'wix'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$build = (Resolve-Path -LiteralPath $BuildPath).Path
$config = Get-Content -LiteralPath "$build/packaging-config.json" -Raw | ConvertFrom-Json
$release = Select-String -LiteralPath "$build/CMakeCache.txt" -Pattern '^CMAKE_BUILD_TYPE:[^=]+=Release$' -Quiet
$multi = Select-String -LiteralPath "$build/CMakeCache.txt" -Pattern '^CMAKE_CONFIGURATION_TYPES:[^=]+=.*Release' -Quiet
$images = @("$build/service/Fora.Service.exe", "$build/service/Release/Fora.Service.exe" |
    Where-Object { Test-Path -LiteralPath $_ -PathType Leaf })
if ($config.pointer_size -ne 8 -or $images.Count -ne 1 -or (-not $multi -and -not $release)) {
    throw 'Build the x64 fora_service target in a clean Release directory first.'
}
$binary = Get-Item -LiteralPath $images[0]
if ($binary.VersionInfo.ProductName -cne 'Fora.Service' -or
    $binary.VersionInfo.ProductVersion -cne $config.service_version -or
    (Get-AuthenticodeSignature -LiteralPath $binary.FullName).Status -ne 'Valid') {
    throw 'Expected a signed Fora.Service executable matching this build.'
}
$output = Join-Path $build 'service/Fora.Service.msi'
if (Test-Path -LiteralPath $output) { throw 'Refusing to overwrite an existing service package.' }
& $Wix build -arch x64 -d "ServiceVersion=$($config.service_version)" -d "ServiceFile=$($binary.FullName)" `
    -intermediateFolder "$build/service/wix" -o $output "$PSScriptRoot/fora_service.wxs"
if ($LASTEXITCODE -ne 0) { throw 'WiX failed to build Fora.Service.msi.' }
& "$PSScriptRoot/check_service_layout.ps1" -Path $output -Version $config.service_version
Write-Output "Sign and verify this MSI before bundling it: $output"
