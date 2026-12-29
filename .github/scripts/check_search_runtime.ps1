#requires -Version 7.0
param(
    [Parameter(Mandatory)][string]$Root,
    [Parameter(Mandatory)][string]$BuildPath,
    [switch]$Distribution
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
# These libraries are loaded on demand, so startup alone cannot verify the deployed files.
$config = Get-Content -LiteralPath "$BuildPath/packaging-config.json" -Raw | ConvertFrom-Json
$libraries = $config.search_libraries
if ($config.search_enabled -isnot [bool] -or $libraries -isnot [array]) {
    throw 'Invalid smart search build configuration.'
}
if (-not $config.search_enabled) {
    if ($libraries.Count -ne 0 -or (Test-Path -LiteralPath "$Root/onnxruntime.dll") -or
        (Test-Path -LiteralPath "$Root/pdfium.dll")) {
        throw 'Unexpected runtime libraries for disabled smart search.'
    }
    return
}
if ($libraries.Count -ne 2) { throw 'Expected both smart search libraries in the build configuration.' }
foreach ($component in @('onnxruntime', 'pdfium')) {
    $records = @($libraries | Where-Object { $_.component -ceq $component })
    if ($records.Count -ne 1 -or $records[0].file -cne "$component.dll") {
        throw "Unexpected smart search build entry for $component."
    }
    $path = Join-Path $Root "$component.dll"
    if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or
        (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ine $records[0].sha256) {
        throw "Missing or modified smart search library: $path"
    }
}
foreach ($notice in @('onnxruntime/LICENSE', 'onnxruntime/ThirdPartyNotices.txt', 'pdfium/LICENSE', 'miniz/LICENSE')) {
    $path = Join-Path "$Root/licenses" $notice
    if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or (Get-Item -LiteralPath $path).Length -eq 0) {
        throw "Missing or empty smart search notice: $path"
    }
}
if (-not (Get-ChildItem -LiteralPath "$Root/licenses/pdfium/licenses" -Recurse -File |
        Where-Object { $_.Length -gt 0 } | Select-Object -First 1)) {
    throw 'Missing PDFium third-party notices.'
}
if ($Distribution -and -not (Select-String -LiteralPath "$Root/THIRD_PARTY_NOTICES.txt" -SimpleMatch 'ONNX Runtime, PDFium and miniz' -Quiet)) {
    throw 'Missing smart search entry in THIRD_PARTY_NOTICES.txt.'
}
