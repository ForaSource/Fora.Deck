#requires -Version 7.0
[CmdletBinding(DefaultParameterSetName='Deployment')]
param(
    [Parameter(Mandatory, ParameterSetName='Deployment')][string]$Root,
    [Parameter(Mandatory, ParameterSetName='Deployment')][string]$BuildPath,
    [Parameter(Mandatory, ParameterSetName='Input')][string]$Package,
    [Parameter(Mandatory, ParameterSetName='Input')][string]$ExpectedVersion,
    [Parameter(Mandatory, ParameterSetName='Input')][string]$ExpectedHash
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

if ($PSCmdlet.ParameterSetName -eq 'Deployment') {
    $config = Get-Content -LiteralPath "$BuildPath/packaging-config.json" -Raw | ConvertFrom-Json
    foreach ($image in 'Fora.Service.exe', 'service/Fora.Service.exe') {
        if (Test-Path -LiteralPath "$Root/$image") {
            throw 'The service must not run from the user-writable desktop deployment.'
        }
    }
    $Package = Join-Path $Root 'Fora.Service.msi'
    $ExpectedHash = $config.service_sha256
    $ExpectedVersion = $config.service_version
    if (-not $ExpectedHash) {
        if (Test-Path -LiteralPath $Package) { throw 'An unexpected service package is present.' }
        return
    }
}
if ($ExpectedHash -notmatch '^[a-fA-F0-9]{64}$' -or -not (Test-Path -LiteralPath $Package -PathType Leaf) -or
    (Get-FileHash -LiteralPath $Package -Algorithm SHA256).Hash -ine $ExpectedHash) {
    throw 'The service package is missing or its SHA256 differs from the approved release.'
}
if ((Get-AuthenticodeSignature -LiteralPath $Package).Status -ne 'Valid') {
    throw 'The service package does not have a trusted Authenticode signature.'
}
& "$PSScriptRoot/../../packaging/check_service_layout.ps1" -Path $Package -Version $ExpectedVersion
