#requires -Version 7.0
param(
    [Parameter(Mandatory)]
    [string]$InstallPath,
    [string]$BuildPath = 'build',
    [switch]$Distribution
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$install_path = (Resolve-Path -LiteralPath $InstallPath).Path
& "$PSScriptRoot/check_service_package.ps1" -Root $install_path -BuildPath $BuildPath
& "$PSScriptRoot/check_search_runtime.ps1" -Root $install_path -BuildPath $BuildPath -Distribution:$Distribution
$required_files = @('foradeck.exe', 'qt.conf', 'Qt6Core.dll', 'Qt6Gui.dll',
    'Qt6Widgets.dll', 'Qt6Network.dll', 'Qt6Concurrent.dll',
    'plugins/platforms/qwindows.dll', 'LICENSE', 'licenses/QtKeychain-BSD-3-Clause.txt')
foreach ($file in $required_files) {
    if (-not (Test-Path -LiteralPath (Join-Path $install_path $file) -PathType Leaf)) {
        throw "Missing installed dependency: $file"
    }
}

$diagnostics = Join-Path $PSScriptRoot '../../build/install-check'
New-Item -ItemType Directory -Force -Path $diagnostics | Out-Null
$start_info = [System.Diagnostics.ProcessStartInfo]::new()
$start_info.FileName = Join-Path $install_path 'foradeck.exe'
$start_info.WorkingDirectory = [IO.Path]::GetTempPath()
$start_info.UseShellExecute = $false
$start_info.RedirectStandardOutput = $true
$start_info.RedirectStandardError = $true
# Qt must load from the install tree, not from the SDK or build directory.
$start_info.Environment['PATH'] = "$env:SystemRoot/System32;$env:SystemRoot"
foreach ($name in @($start_info.Environment.Keys)) {
    if ($name -match '^(QT_|QML|QTDIR$)') { $start_info.Environment.Remove($name) | Out-Null }
}
$start_info.Environment['QT_DEBUG_PLUGINS'] = '1'
$start_info.Environment['QT_FORCE_STDERR_LOGGING'] = '1'
foreach ($mode in @('startup', 'plugin-sandbox')) {
    $start_info.Arguments = if ($mode -eq 'startup') { '--check-startup' } else { '--check-plugin-sandbox' }
    $process = [System.Diagnostics.Process]::new()
    $process.StartInfo = $start_info
    $started = $false
    try {
        $started = $process.Start()
        if (-not $started) { throw 'Failed to start the installed application.' }
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(45000)) {
            throw 'Installed application did not finish its startup check within 45 seconds.'
        }
        if ($process.ExitCode -ne 0) {
            throw "Installed application check $mode failed with exit code $($process.ExitCode)."
        }
    } finally {
        if ($started) {
            if (-not $process.HasExited) {
                $process.Kill($true)
                $process.WaitForExit()
            }
            $stdout.GetAwaiter().GetResult() | Set-Content (Join-Path $diagnostics "$mode-stdout.log") -Encoding utf8
            $stderr.GetAwaiter().GetResult() | Set-Content (Join-Path $diagnostics "$mode-stderr.log") -Encoding utf8
        }
        $process.Dispose()
    }
}
Write-Output 'Install dependencies, isolated startup and plugin sandbox checks passed.'
