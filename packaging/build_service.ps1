#requires -Version 5.1
[CmdletBinding(DefaultParameterSetName='Release')]
param(
    [Parameter(ParameterSetName='Release')][string]$BuildPath = 'cmake-build-release',
    [Parameter(Mandatory, ParameterSetName='Local')][string]$LocalImage,
    [Parameter(Mandatory, ParameterSetName='Local')][string]$LocalOutput,
    [Parameter(Mandatory, ParameterSetName='Local')][string]$Version,
    [string]$Wix = 'wix'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
# CMake can inherit a different PSModulePath from the IDE or from PowerShell 7.
foreach ($module in 'Microsoft.PowerShell.Security', 'Microsoft.PowerShell.Utility', 'Microsoft.PowerShell.Management') {
    Import-Module "$PSHOME/Modules/$module/$module.psd1" -ErrorAction Stop
}

function Build-ServiceInstaller([string]$Image, [string]$Package, [string]$ProductVersion, [switch]$LocalBuild) {
    $binary = Get-Item -LiteralPath $Image
    if ($binary.VersionInfo.ProductName -cne 'Fora.Service' -or
        $binary.VersionInfo.ProductVersion -cne $ProductVersion) {
        throw 'Fora.Service version does not match the client.'
    }
    $intermediate = Join-Path (Split-Path -Parent $Package) 'wix'
    $allowSameVersion = if ($LocalBuild) { 'yes' } else { 'no' }
    & $Wix build -arch x64 -d "ServiceVersion=$ProductVersion" -d "ServiceFile=$Image" `
        -d "AllowSameVersionUpgrades=$allowSameVersion" `
        -intermediateFolder $intermediate -o $Package "$PSScriptRoot/fora_service.wxs"
    if ($LASTEXITCODE -ne 0) { throw 'WiX failed to build Fora.Service.msi.' }
    & "$PSScriptRoot/check_service_layout.ps1" -Path $Package -Version $ProductVersion -LocalBuild:$LocalBuild
}

function Sign-LocalArtifact([string]$File, [Security.Cryptography.X509Certificates.X509Certificate2]$Certificate) {
    # This identity is scoped to one build. The Windows root and publisher stores are never changed.
    $null = Set-AuthenticodeSignature -LiteralPath $File -Certificate $Certificate -HashAlgorithm SHA256 -IncludeChain Signer
    $signature = Get-AuthenticodeSignature -LiteralPath $File
    if (!$signature.SignerCertificate -or $signature.SignerCertificate.Thumbprint -ne $Certificate.Thumbprint -or
        $signature.Status -in @('NotSigned', 'HashMismatch', 'NotSupportedFileFormat', 'Incompatible')) {
        throw "Cannot sign $File with this build's certificate."
    }
    return (Get-FileHash -LiteralPath $File -Algorithm SHA256).Hash.ToLowerInvariant()
}

if ($PSCmdlet.ParameterSetName -eq 'Local') {
    Add-Type -AssemblyName System.Security
    $directory = [IO.Directory]::CreateDirectory($LocalOutput).FullName
    $image = Join-Path $directory 'Fora.Service.exe'
    $package = Join-Path $directory 'Fora.Service.msi'
    $header = Join-Path $directory 'service_package.h'
    Copy-Item -LiteralPath $LocalImage -Destination $image -Force

    # An unnamed CNG key lives only for this invocation. Never persist a PFX or embed a private key.
    $key = [Security.Cryptography.RSACng]::new(3072)
    $certificate = $null
    try {
        $request = [Security.Cryptography.X509Certificates.CertificateRequest]::new(
            'CN=Fora.Deck local development', $key, [Security.Cryptography.HashAlgorithmName]::SHA256,
            [Security.Cryptography.RSASignaturePadding]::Pkcs1)
        $usage = [Security.Cryptography.OidCollection]::new()
        [void]$usage.Add([Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3'))
        $request.CertificateExtensions.Add(
            [Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($usage, $true))
        $request.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new(
            [Security.Cryptography.X509Certificates.X509KeyUsageFlags]::DigitalSignature, $true))
        $now = [DateTimeOffset]::UtcNow
        $certificate = $request.CreateSelfSigned($now.AddMinutes(-5), $now.AddYears(1))
        $imageHash = Sign-LocalArtifact $image $certificate
        Build-ServiceInstaller $image $package $Version -LocalBuild
        $packageHash = Sign-LocalArtifact $package $certificate
        & "$PSScriptRoot/check_service_layout.ps1" -Path $package -Version $Version -LocalBuild

        # Bind both complete signed artifacts to the same client. Windows does not trust a local CA.
        $message = [Text.Encoding]::ASCII.GetBytes("Fora.Service|$Version|$packageHash|$imageHash")
        $content = [Security.Cryptography.Pkcs.ContentInfo]::new($message)
        $cms = [Security.Cryptography.Pkcs.SignedCms]::new($content, $true)
        $signer = [Security.Cryptography.Pkcs.CmsSigner]::new($certificate)
        $signer.IncludeOption = [Security.Cryptography.X509Certificates.X509IncludeOption]::EndCertOnly
        $signer.DigestAlgorithm = [Security.Cryptography.Oid]::new("2.16.840.1.101.3.4.2.1")
        $cms.ComputeSignature($signer, $true)
        $cms.CheckSignature($true)
        $encoded = [Convert]::ToBase64String($cms.Encode())
        $sha = [Security.Cryptography.SHA256]::Create()
        try {
            $pin = [BitConverter]::ToString($sha.ComputeHash($certificate.RawData)).Replace('-', '').ToLowerInvariant()
        } finally { $sha.Dispose() }
        $contents = @"
#pragma once
namespace local_service {
inline constexpr char package_hash[] = "$packageHash";
inline constexpr char image_hash[] = "$imageHash";
inline constexpr char certificate_hash[] = "$pin";
inline constexpr char signature[] = "$encoded";
}
"@
        [IO.File]::WriteAllText($header, $contents, [Text.Encoding]::ASCII)
    } finally {
        if ($certificate) { $certificate.Dispose() }
        $key.Dispose()
    }
    return
}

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
if ((Get-AuthenticodeSignature -LiteralPath $binary.FullName).Status -ne 'Valid') {
    throw 'Expected a signed Fora.Service executable matching this build.'
}
$output = Join-Path $build 'service/Fora.Service.msi'
if (Test-Path -LiteralPath $output) { throw 'Refusing to overwrite an existing service package.' }

Build-ServiceInstaller $binary.FullName $output $config.service_version
Write-Output "Sign and verify this MSI before bundling it: $output"
